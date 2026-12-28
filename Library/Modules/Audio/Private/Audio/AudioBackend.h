#pragma once

#include "Audio/AudioReverb.h"
#include "Audio/AudioTypes.h"
#include "Container/Span.h"
#include "Thread/Atomic.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio::Private
{
    inline constexpr uint32_t kAudioStreamChunkFrames = 4096;
    // キューの深さは仮の値。48 kHz で各チャンクが最大長なら約 1 秒分を保持する。
    inline constexpr uint32_t kAudioStreamQueueDepth = 12;

    enum class AudioBackendEventKind : uint8_t
    {
        Drained,
        VoiceError,
    };

    enum class AudioBackendEventPublishResult : uint8_t
    {
        Published,
        Coalesced,
        StaleHandle,
        StaleEpoch,
        Closed,
    };

    /**
     * Stable per-voice terminal mailbox. It is allocated before backend voice
     * creation and callback publication is lock-free and allocation-free.
     */
    class AudioBackendEventMailbox
    {
    public:
        void Configure(VoiceHandle handle, uint64_t shutdownEpoch) noexcept
        {
            m_bAccepting.Store(false, std::memory_order_release);
            InvalidatePendingEvent();
            m_HandleKey.Store(PackHandle(handle), std::memory_order_relaxed);
            m_ShutdownEpoch.Store(shutdownEpoch, std::memory_order_relaxed);
            m_bAccepting.Store(true, std::memory_order_release);
        }

        void Close() noexcept
        {
            m_bAccepting.Store(false, std::memory_order_release);
            InvalidatePendingEvent();
        }

        [[nodiscard]] AudioBackendEventPublishResult TryPublish(
            VoiceHandle handle,
            uint64_t shutdownEpoch,
            AudioBackendEventKind kind) noexcept
        {
            if (!m_bAccepting.Load(std::memory_order_acquire))
            {
                return AudioBackendEventPublishResult::Closed;
            }
            if (m_HandleKey.Load(std::memory_order_relaxed) != PackHandle(handle))
            {
                return AudioBackendEventPublishResult::StaleHandle;
            }
            if (m_ShutdownEpoch.Load(std::memory_order_relaxed) != shutdownEpoch)
            {
                return AudioBackendEventPublishResult::StaleEpoch;
            }

            uint64_t state = m_State.Load(std::memory_order_acquire);
            if ((state & StateMask) != Empty)
            {
                return AudioBackendEventPublishResult::Coalesced;
            }
            if (!m_State.CompareExchangeStrong(
                    state,
                    state | Writing,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire))
            {
                return AudioBackendEventPublishResult::Coalesced;
            }

            m_EventHandle = handle;
            m_EventShutdownEpoch = shutdownEpoch;
            m_EventKind = kind;
            uint64_t writingState = state | Writing;
            if (!m_State.CompareExchangeStrong(
                    writingState,
                    state | Ready,
                    std::memory_order_release,
                    std::memory_order_relaxed))
            {
                return m_bAccepting.Load(std::memory_order_acquire)
                    ? AudioBackendEventPublishResult::StaleHandle
                    : AudioBackendEventPublishResult::Closed;
            }
            return AudioBackendEventPublishResult::Published;
        }

        [[nodiscard]] bool TryConsume(VoiceHandle& outHandle,
                                      uint64_t& outShutdownEpoch,
                                      AudioBackendEventKind& outKind) noexcept
        {
            uint64_t state = m_State.Load(std::memory_order_acquire);
            if ((state & StateMask) != Ready)
            {
                return false;
            }
            if (!m_State.CompareExchangeStrong(
                    state,
                    (state & ~StateMask) | Reading,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire))
            {
                return false;
            }

            outHandle = m_EventHandle;
            outShutdownEpoch = m_EventShutdownEpoch;
            outKind = m_EventKind;
            m_State.Store(state & ~StateMask, std::memory_order_release);
            return true;
        }

        [[nodiscard]] bool HasPendingEvent() const noexcept
        {
            return (m_State.Load(std::memory_order_acquire) & StateMask) != Empty;
        }

    private:
        static constexpr uint64_t Empty = 0;
        static constexpr uint64_t Writing = 1;
        static constexpr uint64_t Ready = 2;
        static constexpr uint64_t Reading = 3;
        static constexpr uint64_t StateMask = 3;
        static constexpr uint64_t VersionIncrement = 4;

        [[nodiscard]] static constexpr uint64_t PackHandle(VoiceHandle handle) noexcept
        {
            return (static_cast<uint64_t>(handle.Index) << 32) | handle.Generation;
        }

        void InvalidatePendingEvent() noexcept
        {
            const uint64_t state = m_State.Load(std::memory_order_relaxed);
            m_State.Store((state & ~StateMask) + VersionIncrement, std::memory_order_release);
        }

        Thread::Atomic<uint64_t> m_State{Empty};
        Thread::Atomic<uint64_t> m_HandleKey{0};
        Thread::Atomic<uint64_t> m_ShutdownEpoch{0};
        Thread::Atomic<bool> m_bAccepting{false};
        VoiceHandle m_EventHandle;
        uint64_t m_EventShutdownEpoch = 0;
        AudioBackendEventKind m_EventKind = AudioBackendEventKind::Drained;
    };

    class IAudioBackendEventSink
    {
    public:
        virtual ~IAudioBackendEventSink() = default;
        virtual void EnqueueBackendEvent(AudioBackendEventMailbox& mailbox,
                                         VoiceHandle handle,
                                         uint64_t shutdownEpoch,
                                         AudioBackendEventKind kind) noexcept = 0;

        /**
         * @brief 出力装置の喪失や既定の装置の変更を知らせる。shutdownEpoch は Initialize で受け取った値。
         * XAudio2 の処理スレッドや MMDevice の通知スレッドから呼ばれるため、
         * 実装はロックもメモリ確保もせず、atomic の印を立てるだけにする。
         * QuiesceCallbacks または Shutdown が戻った後は呼ばれない。
         */
        virtual void OnBackendDeviceLost(uint64_t shutdownEpoch) noexcept = 0;
    };

    /**
     * Stop is complete only after both consumption is stopped and queued buffers
     * have been flushed. The flags expose a partial adapter failure to the domain.
     */
    struct AudioBackendStopResult
    {
        AudioResult Result = AudioResult::BackendFailure;
        bool bVoiceStopped = false;
        bool bBuffersFlushed = false;
    };

    // 提出するバッファの再生開始位置とループ範囲をフレーム単位で指定する。
    struct AudioBufferDesc
    {
        bool bLoop = false;
        uint32_t LoopBeginFrame = 0;
        uint32_t LoopLengthFrames = 0; // 0 はループ開始から末尾まで。
        uint32_t StartFrame = 0;       // 再生を始めるフレーム。
    };

    struct AudioBackendVoiceDesc
    {
        AudioPcmFormat Format;
        float MaxFrequencyRatio = 2.0f;
        AudioBusId OutputBus = AudioBusId::Se;
        float ReverbSendGain = 0.0f; ///< リバーブの submix への送りの線形倍率 [0, 1]。0 なら送らない。
        bool bStreaming = false; ///< PCM チャンクを順に受け取るボイスか。
    };

    class IAudioBackend
    {
    public:
        virtual ~IAudioBackend() = default;
        /// 初期化に失敗しても、次の装置変更で再試行できるように通知の登録を残してよい。
        /// 残した登録は Shutdown で外す。
        virtual AudioResult Initialize(IAudioBackendEventSink& eventSink, uint64_t shutdownEpoch) = 0;
        /// 既定の出力装置の変更通知を受け取れるときに true を返す。通知機能を持たない場合も既定で true を返す。
        /// Initialize から Shutdown までの間にゲームスレッドから呼ぶ。
        [[nodiscard]] virtual bool IsDeviceChangeNotificationActive() const
        {
            return true;
        }
        /// 装置の変更通知を登録し直し、成功したら true を返す。呼び手が間を空けて再試行するため、失敗は記録しない。
        /// Initialize から Shutdown までの間にゲームスレッドから呼ぶ。
        virtual bool RetryDeviceChangeNotification()
        {
            return true;
        }
        /** @brief 指定のバスへ送る。未作成なら Master へ、Master も未作成なら出力へ直接送る。 */
        virtual AudioResult CreateVoice(VoiceHandle handle,
                                        const AudioBackendVoiceDesc& desc,
                                        AudioBackendEventMailbox& mailbox) = 0;
        /** @brief 既存の呼び出しと派生クラス向けの仮想関数。既定では送り先を Se にして記述構造体版へ渡す。 */
        virtual AudioResult CreateVoice(VoiceHandle handle,
                                        const AudioPcmFormat& format,
                                        float maxFrequencyRatio,
                                        AudioBackendEventMailbox& mailbox)
        {
            AudioBackendVoiceDesc desc;
            desc.Format = format;
            desc.MaxFrequencyRatio = maxFrequencyRatio;
            desc.OutputBus = AudioBusId::Se;
            return CreateVoice(handle, desc, mailbox);
        }
        /** @brief PCM を一括で提出する。ストリームのボイスでは BackendFailure を返す。 */
        virtual AudioResult SubmitVoice(VoiceHandle handle,
                                        Core::Container::Span<const uint8_t> pcmBytes,
                                        const AudioBufferDesc& bufferDesc) = 0;
        /**
         * @brief ストリームのボイスに PCM16 のチャンクを提出する。
         * pcmBytes は空でなく、バイト数は BlockAlignment の倍数で、長さは kAudioStreamChunkFrames フレーム以下とする。
         * バックエンドのスロットへコピーするため、呼び出し元は復帰後すぐに pcmBytes を再利用できる。
         * キューが kAudioStreamQueueDepth 本で満ちていれば BackendFailure を返す。
         * bEndOfStream を指定したチャンクの再生完了時だけ、Drained を 1 回通知する。
         */
        virtual AudioResult SubmitVoiceChunk(VoiceHandle handle, Core::Container::Span<const uint8_t> pcmBytes,
                                             bool bEndOfStream) = 0;
        /** @brief 再生中の 1 本を含む未再生完了のチャンク数を返す。無効なハンドルでは outCount を 0 にして BackendFailure を返す。 */
        virtual AudioResult GetVoiceQueuedBufferCount(VoiceHandle handle, uint32_t& outCount) = 0;
        /**
         * @brief GameThread から、ボイスが再生した標本フレームの累計をクリップの標本化周波数で取得する。
         * @details チャンネル数は掛けず、AudioVoiceDesc::StartFrame で飛ばした分を除き、ループの反復分を含める。
         * 再生開始前は 0、個別の一時停止中と全体停止中は止まった時点の値を返す。
         * 取得できない場合は outSamples を 0 にして BackendFailure を返す。呼び手は Success のときだけ値を使う。
         */
        virtual AudioResult GetVoicePlayedSamples(VoiceHandle handle, uint64_t& outSamples) = 0;
        virtual AudioResult SetVoiceVolume(VoiceHandle handle, float volume) = 0;
        virtual AudioResult SetVoiceFrequencyRatio(VoiceHandle handle, float ratio) = 0;
        // ドメインは常にステレオの左右係数を渡し、バックエンドが出力のスピーカー配置へ展開する。
        virtual AudioResult SetVoiceOutputGains(VoiceHandle handle, float leftGain, float rightGain) = 0;
        // 一時停止と再開では提出済みのバッファを保持し、フラッシュしない。
        virtual AudioResult PauseVoice(VoiceHandle handle) = 0;
        virtual AudioResult ResumeVoice(VoiceHandle handle) = 0;
        virtual AudioResult StartVoice(VoiceHandle handle) = 0;
        virtual AudioBackendStopResult StopVoice(VoiceHandle handle) = 0;
        virtual void QuiesceCallbacks() = 0;
        /**
         * Success is a per-voice lifetime barrier: after returning, the backend
         * must not issue another callback for the handle or retain references to
         * its mailbox or submitted PCM bytes.
         */
        virtual AudioResult DestroyVoice(VoiceHandle handle) = 0;
        /** @brief 全バスを破棄する。再び Initialize した後はバスを作り直す。 */
        virtual void Shutdown() = 0;

        /**
         * @brief Master は親を無視して出力へ直接送り、他のバスは作成済みの親へ送る。
         * @details 作成済みのバスは変更せず AlreadyInState を返す。
         */
        virtual AudioResult CreateBus(AudioBusId bus, AudioBusId parent) = 0;
        /** @brief 作成済みのバスの音量を有限で 0 以上の線形倍率に設定する。 */
        virtual AudioResult SetBusVolume(AudioBusId bus, float gain) = 0;
        // ローパスの遮断周波数 (Hz) と 1/Q を設定する。ドメインは Created・Submitted・Playing の声にだけ呼ぶ。
        virtual AudioResult SetVoiceFilter(VoiceHandle handle, float lowpassCutoffHz, float oneOverQ) = 0;

        // リバーブの submix の値を当てる。ドメインが検査済み（IsValidAudioReverbPreset）の値だけを渡す。
        // リバーブを持たないバックエンドは既定の実装で受け取って捨て、Success を返す。
        virtual AudioResult SetReverbParameters(const AudioReverbPreset& params)
        {
            (void)params;
            return AudioResult::Success;
        }
    };
} // namespace NorvesLib::Modules::Audio::Private

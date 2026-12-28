#include "Audio/AudioDomain.h"

#include "Audio/AudioClipResource.h"
#include "Audio/AudioOcclusionUpdater.h"
#include "Audio/AudioStreamFeeder.h"
#include "Audio/AudioStreamResource.h"
#include "Audio/ISoundSystem.h"
#include "Container/VariableArray.h"
#include "Debug/FrameTimeline.h"
#include "Logging/LogMacros.h"
#include "Math/MathTypes.h"
#include "Thread/Atomic.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Audio
{
    bool IsPlayableVoiceDesc(uint64_t frameCount, uint64_t pcmBytes, const AudioVoiceDesc& desc) noexcept
    {
        if (pcmBytes == 0 || pcmBytes > kAudioMaxVoicePcmBytes || static_cast<uint32_t>(desc.OutputBus) >= kAudioBusCount)
        {
            return false;
        }
        if (!std::isfinite(desc.MaxPitchSemitones) || desc.MaxPitchSemitones < 0.0f ||
            desc.MaxPitchSemitones > kAudioMaxVoicePitchSemitones || desc.StartFrame >= frameCount)
        {
            return false;
        }
        if (!std::isfinite(desc.ReverbSendGain) || desc.ReverbSendGain < 0.0f || desc.ReverbSendGain > 1.0f)
        {
            return false;
        }
        if (!desc.bLoop)
        {
            return desc.LoopBeginFrame == 0 && desc.LoopLengthFrames == 0;
        }
        if (desc.LoopBeginFrame >= frameCount || desc.LoopLengthFrames > frameCount - desc.LoopBeginFrame)
        {
            return false;
        }
        return desc.LoopLengthFrames == 0 || desc.StartFrame < desc.LoopBeginFrame + desc.LoopLengthFrames;
    }
}

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        constexpr float kDefaultMaxFrequencyRatio = 2.0f;
        constexpr float kMinFrequencyRatio = kAudioMinVoiceFrequencyRatio;
        // 続けて来る通知をまとめる間。根拠の無い仮の値。
        constexpr double kDeviceLostCoalesceSeconds = 0.5;
        // 装置の変更通知を登録し直す間隔。秒数は仮の値。
        constexpr double kDeviceNotifyRetrySeconds = 2.0;

        [[nodiscard]] constexpr bool CanControlVoice(AudioVoiceState state) noexcept
        {
            return state == AudioVoiceState::Created || state == AudioVoiceState::Submitted ||
                   state == AudioVoiceState::Playing;
        }

        [[nodiscard]] AudioResult BusOperationResult(AudioResult result) noexcept
        {
            return result == AudioResult::Success || result == AudioResult::AlreadyInState
                ? result
                : AudioResult::BackendFailure;
        }

        struct BackendEvent
        {
            VoiceHandle Handle;
            uint64_t ShutdownEpoch = 0;
            AudioBackendEventKind Kind = AudioBackendEventKind::Drained;
        };

        struct ActiveVoiceRecord
        {
            uint32_t Generation = 1;
            AudioVoiceState State = AudioVoiceState::Destroyed;
            Core::Container::TSharedPtr<AudioClipResource> Clip;
            Core::Asset::AssetBlob PcmPayload;
            Core::Container::TSharedPtr<AudioStreamResource> Stream;
            Core::Asset::AssetBlob StreamPayload;
            AudioStreamFeeder StreamFeeder;
            Core::Container::TUniquePtr<AudioBackendEventMailbox> Mailbox;
            float MaxFrequencyRatio = 2.0f;
            float UserVolume = 1.0f;   ///< 呼び手が指定した線形音量。
            float AcousticGain = 1.0f; ///< 遮蔽による線形利得。
            bool bPaused = false;        ///< 呼び手が一時停止を要求している。
            bool bSuspendPaused = false; ///< 全体停止の解除時にこのボイスを再開する。
            bool bBackendStarted = false; ///< バックエンドで一度でも開始に成功した。
            bool bStreaming = false;
            bool bStreamUnderrun = false;
            bool bBackendVoiceCreated = false;
            bool bCountedActive = false;
            bool bRetired = false;
            bool bVoiceErrorHold = false; ///< ボイスのエラー後、作り直しを待つ間は Drained にしない。
            std::chrono::steady_clock::time_point VoiceErrorHoldDeadline{}; ///< 作り直しの予約を待つ期限。
        };

        class AudioService final : public IAudioService, private IAudioBackendEventSink
        {
            friend class AudioServiceTestAccess;

        public:
            explicit AudioService(Core::Container::TUniquePtr<IAudioBackend> backend)
                : m_Backend(std::move(backend))
            {
            }

            ~AudioService() override
            {
                Shutdown();
            }

            AudioResult Initialize() override
            {
                if (m_bShutdown || m_bInitialized || m_bBackendSilent)
                {
                    return AudioResult::AlreadyInState;
                }
                if (!m_Backend)
                {
                    return AudioResult::BackendFailure;
                }

                if (InitializeBackendForNextEpoch() != AudioResult::Success)
                {
                    m_Backend->Shutdown();
                    // 初回の初期化中に届いた通知で、失敗後に自動で起動しないようにする。
                    m_DeviceLostEpoch.Store(0, std::memory_order_relaxed);
                    return AudioResult::BackendFailure;
                }
                return AudioResult::Success;
            }

            AudioResult CreateVoice(const Core::Container::TSharedPtr<AudioClipResource>& clip,
                                    VoiceHandle& outHandle) override
            {
                return CreateVoice(clip, AudioVoiceDesc{}, outHandle);
            }

            AudioResult CreateVoice(const Core::Container::TSharedPtr<AudioClipResource>& clip,
                                    const AudioVoiceDesc& desc,
                                    VoiceHandle& outHandle) override
            {
                outHandle = {};
                if (!m_bInitialized || m_bShutdown || !clip || !clip->IsValid())
                {
                    return AudioResult::InvalidState;
                }

                if (!IsPlayableVoiceDesc(clip->GetFrameCount(), clip->GetPcmBlob().GetSize(), desc))
                {
                    return AudioResult::InvalidState;
                }

                const VoiceHandle handle = AcquireSlot(desc);
                ActiveVoiceRecord& record = m_Voices[handle.Index];
                record.Clip = clip;
                record.PcmPayload = clip->GetPcmBlob();
                if (CreateBackendVoice(handle, clip->GetFormat(), desc) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }

                // PCM 全体が 2 GiB 以下で、再生位置と区間もその範囲内なので 32 ビットに収まる。
                const AudioBufferDesc bufferDesc{
                    .bLoop = desc.bLoop,
                    .LoopBeginFrame = static_cast<uint32_t>(desc.LoopBeginFrame),
                    .LoopLengthFrames = static_cast<uint32_t>(desc.LoopLengthFrames),
                    .StartFrame = static_cast<uint32_t>(desc.StartFrame),
                };
                const AudioResult result = m_Backend->SubmitVoice(handle, record.PcmPayload.GetSpan(), bufferDesc);
                return FinishVoiceSubmission(handle, result, outHandle);
            }

            AudioResult CreateStreamVoice(const Core::Container::TSharedPtr<AudioStreamResource>& stream,
                                          const AudioVoiceDesc& desc,
                                          VoiceHandle& outHandle) override
            {
                outHandle = {};
                if (!m_bInitialized || m_bShutdown || !stream || !stream->IsValid())
                {
                    return AudioResult::InvalidState;
                }

                const uint64_t totalFrames = stream->GetFrameCount();
                const AudioPcmFormat& format = stream->GetFormat();
                // ストリームはチャンク単位で提出するので、PCM のサイズ上限はチャンク 1 本分で検査する。
                if (!IsPlayableVoiceDesc(totalFrames, GetStreamChunkBytes(format), desc))
                {
                    return AudioResult::InvalidState;
                }

                const VoiceHandle handle = AcquireSlot(desc);
                ActiveVoiceRecord& record = m_Voices[handle.Index];
                record.Stream = stream;
                record.StreamPayload = stream->GetSourceBlob();
                record.bStreaming = true;
                const AudioStreamFeederDesc feederDesc{
                    .TotalFrames = totalFrames,
                    .ChannelCount = format.ChannelCount,
                    .StartFrame = desc.StartFrame,
                    .bLoop = desc.bLoop,
                    .LoopBeginFrame = desc.LoopBeginFrame,
                    .LoopEndFrame = desc.LoopLengthFrames == 0
                        ? totalFrames
                        : desc.LoopBeginFrame + desc.LoopLengthFrames,
                    .ChunkFrames = kAudioStreamChunkFrames,
                };
                if (!record.StreamFeeder.Initialize(stream->CreateDecoder(), feederDesc))
                {
                    ReleaseSlot(handle.Index);
                    return AudioResult::InvalidState;
                }
                if (CreateBackendVoice(handle, format, desc) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                return FinishVoiceSubmission(handle, FillStreamQueue(handle, 0), outHandle);
            }

            AudioResult CreateBus(AudioBusId bus, AudioBusId parent) override
            {
                if (!m_bInitialized || m_bShutdown || static_cast<uint32_t>(bus) >= kAudioBusCount ||
                    (bus != AudioBusId::Master && static_cast<uint32_t>(parent) >= kAudioBusCount))
                {
                    return AudioResult::InvalidState;
                }
                return BusOperationResult(m_Backend->CreateBus(bus, parent));
            }

            AudioResult SetBusVolume(AudioBusId bus, float gain) override
            {
                if (!m_bInitialized || m_bShutdown || static_cast<uint32_t>(bus) >= kAudioBusCount ||
                    !std::isfinite(gain) || gain < 0.0f)
                {
                    return AudioResult::InvalidState;
                }
                return BusOperationResult(m_Backend->SetBusVolume(bus, gain));
            }

            AudioResult SetReverbParameters(const AudioReverbPreset& params) override
            {
                if (!m_bInitialized || m_bShutdown || !IsValidAudioReverbPreset(params))
                {
                    return AudioResult::InvalidState;
                }
                return m_Backend->SetReverbParameters(params) == AudioResult::Success
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            void GetSpatialVoices(Core::Container::VariableArray<AudioSpatialVoiceRecord>& outVoices) const override
            {
                outVoices.clear();
                // 終了したサービスは物理 voice を持たないので空で返す。
                if (m_bShutdown)
                {
                    return;
                }
                if (m_SpatialVoiceSource)
                {
                    m_SpatialVoiceSource->GetSpatialVoices(outVoices);
                }
            }

            AudioResult SetVoiceVolume(VoiceHandle handle, float volume) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!std::isfinite(volume) || volume < 0.0f || !CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                if (m_Backend->SetVoiceVolume(handle, volume * record->AcousticGain) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                record->UserVolume = volume;
                return AudioResult::Success;
            }

            AudioResult SetVoiceAcoustics(VoiceHandle handle, const VoiceAcousticParams& params) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!std::isfinite(params.TargetGainDb) || !std::isfinite(params.LowpassCutoffHz) ||
                    !CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }

                const float gainDb = std::clamp(params.TargetGainDb, kVoiceAcousticMinGainDb, 0.0f);
                const float gain = std::pow(10.0f, gainDb / 20.0f);
                const float cutoff = std::clamp(params.LowpassCutoffHz, kVoiceAcousticMinCutoffHz, kVoiceAcousticMaxCutoffHz);
                const AudioResult volumeResult = m_Backend->SetVoiceVolume(handle, record->UserVolume * gain);
                const AudioResult filterResult = m_Backend->SetVoiceFilter(handle, cutoff, kVoiceLowpassOneOverQ);
                if (volumeResult != AudioResult::Success || filterResult != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                record->AcousticGain = gain;
                return AudioResult::Success;
            }

            AudioResult SetVoicePitch(VoiceHandle handle, float semitones) override
            {
                const ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!std::isfinite(semitones) || !CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                const float boundedSemitones = std::clamp(semitones, -120.0f, 120.0f);
                const float ratio = std::clamp(std::exp2(boundedSemitones / 12.0f),
                                               kMinFrequencyRatio,
                                               record->MaxFrequencyRatio);
                return m_Backend->SetVoiceFrequencyRatio(handle, ratio) == AudioResult::Success
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetVoicePan(VoiceHandle handle, float pan) override
            {
                const ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!std::isfinite(pan) || !CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                const float boundedPan = std::clamp(pan, -1.0f, 1.0f);
                const float angle = (boundedPan + 1.0f) * Math::Constants::PI / 4.0f;
                return m_Backend->SetVoiceOutputGains(handle, std::cos(angle), std::sin(angle)) == AudioResult::Success
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetVoiceOutputGains(VoiceHandle handle, float leftGain, float rightGain) override
            {
                const ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!std::isfinite(leftGain) || leftGain < 0.0f || !std::isfinite(rightGain) || rightGain < 0.0f ||
                    !CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                return m_Backend->SetVoiceOutputGains(handle, leftGain, rightGain) == AudioResult::Success
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetVoiceFrequencyRatio(VoiceHandle handle, float ratio) override
            {
                const ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!std::isfinite(ratio) || ratio <= 0.0f || !CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                const float boundedRatio = std::clamp(ratio, kMinFrequencyRatio, record->MaxFrequencyRatio);
                return m_Backend->SetVoiceFrequencyRatio(handle, boundedRatio) == AudioResult::Success
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetSuspended(bool bSuspended)
            {
                if (m_bBackendSilent)
                {
                    // 出力が戻った後に作る声にも、最新の停止状態を反映する。
                    m_bSuspended = bSuspended;
                    return AudioResult::Success;
                }
                if (!m_bInitialized || m_bShutdown)
                {
                    return AudioResult::InvalidState;
                }
                if (m_bSuspended == bSuspended)
                {
                    return AudioResult::AlreadyInState;
                }
                m_bSuspended = bSuspended;
                AudioResult result = AudioResult::Success;
                for (uint32_t index = 0; index < m_Voices.size(); ++index)
                {
                    ActiveVoiceRecord& record = m_Voices[index];
                    if (record.State != AudioVoiceState::Playing || !record.bBackendVoiceCreated ||
                        record.bPaused || record.bSuspendPaused == bSuspended)
                    {
                        continue;
                    }
                    if (ApplySuspendPause({index, record.Generation}, record) != AudioResult::Success)
                    {
                        result = AudioResult::BackendFailure;
                    }
                }
                return result;
            }

            AudioResult PauseVoice(VoiceHandle handle) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                if (record->bPaused)
                {
                    return AudioResult::AlreadyInState;
                }
                if (record->State == AudioVoiceState::Playing && !record->bSuspendPaused &&
                    PauseBackendVoice(handle, *record) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                record->bPaused = true;
                record->bSuspendPaused = false;
                return AudioResult::Success;
            }

            AudioResult ResumeVoice(VoiceHandle handle) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                if (!record->bPaused)
                {
                    // 全体停止の解除に失敗した声には、個別の再開要求でも再試行できる。
                    if (!m_bSuspended && record->bSuspendPaused)
                    {
                        return ApplySuspendPause(handle, *record);
                    }
                    return AudioResult::AlreadyInState;
                }
                if (record->State == AudioVoiceState::Playing && !m_bSuspended &&
                    ResumeOrStartBackendVoice(handle, *record) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                record->bPaused = false;
                record->bSuspendPaused = record->State == AudioVoiceState::Playing && m_bSuspended;
                return AudioResult::Success;
            }

            AudioResult StartVoice(VoiceHandle handle) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (record->State == AudioVoiceState::Playing)
                {
                    return AudioResult::AlreadyInState;
                }
                if (record->State != AudioVoiceState::Submitted)
                {
                    return AudioResult::InvalidState;
                }
                if (m_bSuspended || record->bPaused)
                {
                    record->State = AudioVoiceState::Playing;
                    record->bSuspendPaused = m_bSuspended && !record->bPaused;
                    return AudioResult::Success;
                }
                if (ResumeOrStartBackendVoice(handle, *record) != AudioResult::Success)
                {
                    if (m_Backend->DestroyVoice(handle) == AudioResult::Success)
                    {
                        ReleaseSlot(handle.Index);
                    }
                    else
                    {
                        QuarantineSlot(handle.Index);
                    }
                    return AudioResult::BackendFailure;
                }
                record->State = AudioVoiceState::Playing;
                return AudioResult::Success;
            }

            AudioResult StopVoice(VoiceHandle handle) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (record->State == AudioVoiceState::Stopping || record->State == AudioVoiceState::Drained)
                {
                    return AudioResult::AlreadyInState;
                }
                if (record->State != AudioVoiceState::Playing)
                {
                    return AudioResult::InvalidState;
                }
                const AudioBackendStopResult stopResult = m_Backend->StopVoice(handle);
                if (stopResult.Result != AudioResult::Success)
                {
                    if (stopResult.bVoiceStopped)
                    {
                        QuarantineSlot(handle.Index);
                    }
                    return AudioResult::BackendFailure;
                }
                if (!stopResult.bVoiceStopped || !stopResult.bBuffersFlushed)
                {
                    QuarantineSlot(handle.Index);
                    return AudioResult::BackendFailure;
                }
                record->State = AudioVoiceState::Stopping;
                record->bPaused = false;
                record->bSuspendPaused = false;
                return AudioResult::Success;
            }

            AudioResult DestroyVoice(VoiceHandle handle) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (record->State != AudioVoiceState::Drained)
                {
                    return AudioResult::InvalidState;
                }
                if (record->bBackendVoiceCreated && m_Backend->DestroyVoice(handle) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                ReleaseSlot(handle.Index);
                return AudioResult::Success;
            }

            AudioResult AbortVoice(VoiceHandle handle) override
            {
                ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (record->State == AudioVoiceState::Quarantined)
                {
                    return AudioResult::InvalidState;
                }
                if (record->State == AudioVoiceState::Playing)
                {
                    const AudioBackendStopResult stopResult = m_Backend->StopVoice(handle);
                    if (stopResult.Result != AudioResult::Success)
                    {
                        if (stopResult.bVoiceStopped)
                        {
                            QuarantineSlot(handle.Index);
                        }
                        return AudioResult::BackendFailure;
                    }
                    if (!stopResult.bVoiceStopped || !stopResult.bBuffersFlushed)
                    {
                        QuarantineSlot(handle.Index);
                        return AudioResult::BackendFailure;
                    }
                }
                if (record->bBackendVoiceCreated && m_Backend->DestroyVoice(handle) != AudioResult::Success)
                {
                    QuarantineSlot(handle.Index);
                    return AudioResult::BackendFailure;
                }

                // XAudio2 の DestroyVoice は音声処理スレッドが空くまで同期的に待つため、
                // 復帰後にそのボイスのコールバックは来ない。復帰前に届いた通知も、
                // メールボックスの Close と世代の更新により新しいボイスには混ざらない。
                ReleaseSlot(handle.Index);
                return AudioResult::Success;
            }

            AudioResult GetVoiceState(VoiceHandle handle, AudioVoiceState& outState) const override
            {
                const ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                outState = record->State;
                return AudioResult::Success;
            }

            AudioResult GetVoicePlayedSamples(VoiceHandle handle, uint64_t& outSamples) const override
            {
                outSamples = 0;
                const ActiveVoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::StaleHandle;
                }
                if (!CanControlVoice(record->State))
                {
                    return AudioResult::InvalidState;
                }
                uint64_t samples = 0;
                if (m_Backend->GetVoicePlayedSamples(handle, samples) != AudioResult::Success)
                {
                    return AudioResult::BackendFailure;
                }
                outSamples = samples;
                return AudioResult::Success;
            }

            AudioOcclusionUpdater& GetOcclusionUpdater()
            {
                return m_Occlusion;
            }

            void SetAcousticsEvaluator(const Core::Scene::AcousticTransmissionEvaluator* evaluator)
            {
                m_AcousticsEvaluator = evaluator;
            }

            void SetSpatialVoiceSource(const ISoundSystem* source)
            {
                m_SpatialVoiceSource = source;
            }

            [[nodiscard]] uint64_t GetBackendResetCount() const noexcept
            {
                return m_BackendResetCount;
            }

            [[nodiscard]] bool IsBackendReady() const noexcept
            {
                return m_bInitialized && !m_bShutdown;
            }

            void EnterSilentMode()
            {
                if (!IsBackendReady())
                {
                    return;
                }

                DrainAndDestroyBackendVoices(/*bShutdownFollows=*/false);
                m_bInitialized = false;
                m_bBackendSilent = true;
                LOG_WARNING("AUDIO_DEVICE reinit=failed reason=mixer epoch=%llu 作り直しの後にバスと音量を戻せませんでした。音なしで続け、次の装置の変更で再び試します。",
                            static_cast<unsigned long long>(m_ShutdownEpoch));
            }

            void Tick() override
            {
                if (m_bShutdown)
                {
                    return;
                }

                constexpr auto coalesceInterval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(kDeviceLostCoalesceSeconds));
                const auto now = std::chrono::steady_clock::now();
                const uint64_t lostEpoch = m_DeviceLostEpoch.Exchange(0, std::memory_order_acq_rel);
                if (lostEpoch != 0)
                {
                    if (lostEpoch != m_ShutdownEpoch)
                    {
                        ++m_LateEventCount;
                    }
                    else if (!m_bReinitScheduled)
                    {
                        m_bReinitScheduled = true;
                        m_ReinitDeadline = now + coalesceInterval;
                    }
                }
                RetryDeviceNotificationIfNeeded(now);
                if (m_bReinitScheduled && now >= m_ReinitDeadline)
                {
                    m_bReinitScheduled = false;
                    ReinitializeBackend();
                }

                for (ActiveVoiceRecord& voice : m_Voices)
                {
                    if (!voice.Mailbox)
                    {
                        continue;
                    }
                    BackendEvent event;
                    if (!voice.Mailbox->TryConsume(event.Handle, event.ShutdownEpoch, event.Kind))
                    {
                        continue;
                    }
                    if (event.ShutdownEpoch != m_ShutdownEpoch)
                    {
                        ++m_LateEventCount;
                        continue;
                    }
                    ActiveVoiceRecord* record = Resolve(event.Handle);
                    if (record == nullptr)
                    {
                        ++m_StaleEventCount;
                        continue;
                    }
                    if (record->State == AudioVoiceState::Quarantined)
                    {
                        ++m_StaleEventCount;
                        continue;
                    }
                    if (record->bVoiceErrorHold || record->State == AudioVoiceState::Drained)
                    {
                        continue;
                    }
                    if (event.Kind == AudioBackendEventKind::VoiceError)
                    {
                        // ボイスを作り直すだけでは復旧できない場合、エンジンの致命的なエラーも届く。
                        // ここで Drained にすると SoundSystem がループ再生の記録を解放してしまう。
                        // 復旧後に再生を再開できるよう、バックエンドの作り直しの予約を待つ。
                        record->State = AudioVoiceState::Stopping;
                        record->bPaused = false;
                        record->bSuspendPaused = false;
                        record->bVoiceErrorHold = true;
                        record->VoiceErrorHoldDeadline = now + coalesceInterval;
                        continue;
                    }
                    if (record->State == AudioVoiceState::Playing)
                    {
                        record->State = AudioVoiceState::Stopping;
                        record->bPaused = false;
                        record->bSuspendPaused = false;
                    }
                    if (record->State == AudioVoiceState::Stopping)
                    {
                        record->State = AudioVoiceState::Drained;
                        record->bPaused = false;
                        record->bSuspendPaused = false;
                    }
                    else
                    {
                        ++m_StaleEventCount;
                    }
                }

                for (ActiveVoiceRecord& record : m_Voices)
                {
                    if (!record.bVoiceErrorHold)
                    {
                        continue;
                    }
                    if (record.State != AudioVoiceState::Stopping)
                    {
                        record.bVoiceErrorHold = false;
                    }
                    else if (!m_bReinitScheduled && now >= record.VoiceErrorHoldDeadline)
                    {
                        record.State = AudioVoiceState::Drained;
                        record.bPaused = false;
                        record.bVoiceErrorHold = false;
                    }
                }

                PumpStreams();
                float dt = 0.0f;
                if (m_bOcclusionClockStarted)
                {
                    // 長い停止の後も遮蔽の利得と遮断周波数が目標へ跳ばないよう、経過時間に上限を設ける。
                    dt = std::min(std::chrono::duration<float>(now - m_LastOcclusionTick).count(), 0.1f);
                }
                m_LastOcclusionTick = now;
                m_bOcclusionClockStarted = true;
                m_Occlusion.Tick(*this, m_AcousticsEvaluator, dt);
            }

            AudioResult Shutdown() override
            {
                if (m_bShutdown)
                {
                    return AudioResult::AlreadyInState;
                }
                m_bShutdown = true;
                m_Occlusion.Reset();
                m_bOcclusionClockStarted = false;
                if (!m_Backend)
                {
                    return AudioResult::BackendFailure;
                }

                m_bAcceptingEvents.Store(false, std::memory_order_release);

                bool bBackendFailure = false;
                if (m_bInitialized)
                {
                    for (uint32_t index = 0; index < m_Voices.size(); ++index)
                    {
                        ActiveVoiceRecord& record = m_Voices[index];
                        if (record.State == AudioVoiceState::Playing)
                        {
                            const VoiceHandle handle{index, record.Generation};
                            const AudioBackendStopResult stopResult = m_Backend->StopVoice(handle);
                            if (stopResult.Result != AudioResult::Success)
                            {
                                bBackendFailure = true;
                            }
                            record.State = AudioVoiceState::Stopping;
                        }
                        else if (record.State == AudioVoiceState::Submitted || record.State == AudioVoiceState::Created)
                        {
                            record.State = AudioVoiceState::Stopping;
                        }
                    }

                    m_Backend->QuiesceCallbacks();
                    DrainEventsForShutdown();
                }

                if (m_bInitialized || m_bBackendSilent)
                {
                    for (uint32_t index = 0; index < m_Voices.size(); ++index)
                    {
                        ActiveVoiceRecord& record = m_Voices[index];
                        if (record.State == AudioVoiceState::Destroyed)
                        {
                            continue;
                        }
                        const VoiceHandle handle{index, record.Generation};
                        if (record.bBackendVoiceCreated &&
                            m_Backend->DestroyVoice(handle) != AudioResult::Success)
                        {
                            bBackendFailure = true;
                            QuarantineSlot(index);
                            continue;
                        }
                        ReleaseSlot(index);
                    }
                }
                m_Backend->Shutdown();
                m_bInitialized = false;
                m_bBackendSilent = false;
                m_bReinitScheduled = false;
                m_bNotifyRetryArmed = false;
                return bBackendFailure ? AudioResult::BackendFailure : AudioResult::Success;
            }

            AudioDiagnostics GetDiagnostics() const override
            {
                AudioDiagnostics diagnostics;
                diagnostics.ActiveVoiceCount = m_ActiveVoiceCount;
                diagnostics.InFlightCallbackCount = m_InFlightCallbacks.Load();
                diagnostics.StaleEventCount = m_StaleEventCount.Load();
                diagnostics.LateEventCount = m_LateEventCount.Load();
                diagnostics.DroppedEventCount = m_DroppedEventCount.Load();
                diagnostics.QuarantinedVoiceCount = m_QuarantinedVoiceCount;
                diagnostics.PendingEventCount = GetPendingEventCount();
                diagnostics.StreamUnderrunCount = m_StreamUnderrunCount;
#if NORVES_ENABLE_STATS
                constexpr uint64_t kNanosecondsPerSecond = 1'000'000'000;
                const uint64_t ticksPerSecond = static_cast<uint64_t>(Debug::FrameTimeline::TicksPerSecond());
                // 累計に直接倍率を掛けると桁があふれるため、秒と 1 秒未満の端数に分ける。
                const uint64_t seconds = m_StreamDecodeTicks / ticksPerSecond;
                const uint64_t remainder = m_StreamDecodeTicks % ticksPerSecond;
                diagnostics.StreamDecodeNanoseconds = seconds * kNanosecondsPerSecond +
                    remainder * kNanosecondsPerSecond / ticksPerSecond;
#endif
                return diagnostics;
            }

        private:
            AudioResult InitializeBackendForNextEpoch()
            {
                ++m_ShutdownEpoch;
                if (m_ShutdownEpoch == 0)
                {
                    ++m_ShutdownEpoch;
                }
                const AudioResult result = m_Backend->Initialize(*this, m_ShutdownEpoch);
                if (result != AudioResult::Success)
                {
                    m_bAcceptingEvents.Store(false, std::memory_order_release);
                    return result;
                }
                m_bAcceptingEvents.Store(true, std::memory_order_release);
                m_bInitialized = true;
                m_bBackendSilent = false;
                return AudioResult::Success;
            }

            void DrainAndDestroyBackendVoices(bool bShutdownFollows)
            {
                m_bAcceptingEvents.Store(false, std::memory_order_release);
                for (ActiveVoiceRecord& record : m_Voices)
                {
                    if (CanControlVoice(record.State) || record.State == AudioVoiceState::Stopping)
                    {
                        // 呼び手が解放するまでハンドルと有効な声の数を保つ。
                        record.State = AudioVoiceState::Drained;
                        record.bPaused = false;
                        record.bSuspendPaused = false;
                        record.bVoiceErrorHold = false;
                    }
                }

                // QuiesceCallbacks は装置の通知も止めるので、音なしで次の通知を待つ間は呼ばない。
                if (bShutdownFollows && m_bInitialized)
                {
                    m_Backend->QuiesceCallbacks();
                }
                // Drained のメールボックスは開いたままにし、残った通知を Tick で旧世代として数える。
                for (uint32_t index = 0; index < m_Voices.size(); ++index)
                {
                    ActiveVoiceRecord& record = m_Voices[index];
                    if (!record.bBackendVoiceCreated)
                    {
                        continue;
                    }
                    const AudioResult result = m_Backend->DestroyVoice({index, record.Generation});
                    // 直後に Shutdown しない場合、破棄できなかった声は PCM を参照している可能性がある。
                    record.bBackendVoiceCreated = !bShutdownFollows && result != AudioResult::Success;
                    record.bBackendStarted = false;
                    if (record.State == AudioVoiceState::Quarantined && result == AudioResult::Success)
                    {
                        ReleaseSlot(index);
                    }
                }
            }

            void RetryDeviceNotificationIfNeeded(std::chrono::steady_clock::time_point now)
            {
                if ((!m_bInitialized && !m_bBackendSilent) || m_Backend->IsDeviceChangeNotificationActive())
                {
                    m_bNotifyRetryArmed = false;
                    return;
                }

                constexpr auto retryInterval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(kDeviceNotifyRetrySeconds));
                if (!m_bNotifyRetryArmed)
                {
                    m_bNotifyRetryArmed = true;
                    m_NotifyRetryDeadline = now + retryInterval;
                    return;
                }
                if (now < m_NotifyRetryDeadline)
                {
                    return;
                }
                if (!m_Backend->RetryDeviceChangeNotification())
                {
                    m_NotifyRetryDeadline = now + retryInterval;
                    return;
                }

                m_bNotifyRetryArmed = false;
                if (m_bBackendSilent)
                {
                    // 登録が外れていた間の装置変更を見逃していても、この Tick で今の出力を試す。
                    m_bReinitScheduled = true;
                    m_ReinitDeadline = now;
                }
            }

            void ReinitializeBackend()
            {
                // Initialize で通知を登録し直すので、前の登録に対する再試行の予約を取り消す。
                m_bNotifyRetryArmed = false;
                DrainAndDestroyBackendVoices(/*bShutdownFollows=*/true);
                m_Backend->Shutdown();

                // 破棄に失敗した声の PCM は、バックエンドが参照を手放すまで保持する。
                for (uint32_t index = 0; m_QuarantinedVoiceCount > 0 && index < m_Voices.size(); ++index)
                {
                    if (m_Voices[index].State == AudioVoiceState::Quarantined)
                    {
                        ReleaseSlot(index);
                    }
                }

                const AudioResult result = InitializeBackendForNextEpoch();
                ++m_BackendResetCount;
                if (result == AudioResult::Success)
                {
                    LOG_INFO("AUDIO_DEVICE reinit=ok epoch=%llu 音の出力の装置に合わせて作り直しました。",
                             static_cast<unsigned long long>(m_ShutdownEpoch));
                }
                else
                {
                    // 装置変更の通知を受け取れるように、次の再試行か終了まで登録を残す。
                    m_bInitialized = false;
                    m_bBackendSilent = true;
                    LOG_WARNING("AUDIO_DEVICE reinit=failed epoch=%llu 音の出力を作り直せませんでした。音なしで続け、次の装置の変更で再び試します。",
                                static_cast<unsigned long long>(m_ShutdownEpoch));
                }
            }

            AudioResult PauseBackendVoice(VoiceHandle handle, const ActiveVoiceRecord& record)
            {
                return record.bBackendStarted ? m_Backend->PauseVoice(handle) : AudioResult::Success;
            }

            AudioResult ResumeOrStartBackendVoice(VoiceHandle handle, ActiveVoiceRecord& record)
            {
                if (record.bBackendStarted)
                {
                    return m_Backend->ResumeVoice(handle);
                }
                const AudioResult result = m_Backend->StartVoice(handle);
                if (result == AudioResult::Success)
                {
                    record.bBackendStarted = true;
                }
                return result;
            }

            AudioResult ApplySuspendPause(VoiceHandle handle, ActiveVoiceRecord& record)
            {
                const AudioResult result = m_bSuspended ? PauseBackendVoice(handle, record) : ResumeOrStartBackendVoice(handle, record);
                if (result != AudioResult::Success)
                {
                    LOG_WARNING("AUDIO_PAUSE suspended=%d voice=%u result=%d ボイスの一時停止状態を変更できませんでした。",
                                m_bSuspended, handle.Index, static_cast<int>(result));
                    return AudioResult::BackendFailure;
                }
                record.bSuspendPaused = m_bSuspended;
                return AudioResult::Success;
            }

            void EnqueueBackendEvent(AudioBackendEventMailbox& mailbox,
                                     VoiceHandle handle,
                                     uint64_t shutdownEpoch,
                                     AudioBackendEventKind kind) noexcept override
            {
                ++m_InFlightCallbacks;
                if (!m_bAcceptingEvents.Load(std::memory_order_acquire))
                {
                    ++m_LateEventCount;
                }
                else
                {
                    switch (mailbox.TryPublish(handle, shutdownEpoch, kind))
                    {
                    case AudioBackendEventPublishResult::Published:
                        break;
                    case AudioBackendEventPublishResult::Coalesced:
                        ++m_DroppedEventCount;
                        break;
                    case AudioBackendEventPublishResult::StaleHandle:
                        ++m_StaleEventCount;
                        break;
                    case AudioBackendEventPublishResult::StaleEpoch:
                        ++m_LateEventCount;
                        break;
                    case AudioBackendEventPublishResult::Closed:
                        ++m_StaleEventCount;
                        break;
                    }
                }
                --m_InFlightCallbacks;
            }

            void OnBackendDeviceLost(uint64_t shutdownEpoch) noexcept override
            {
                if (shutdownEpoch == 0)
                {
                    ++m_LateEventCount;
                    return;
                }

                // 音なしの間も装置の通知は受け付ける。遅れて届いた古い世代で上書きしない。
                uint64_t pending = m_DeviceLostEpoch.Load(std::memory_order_relaxed);
                while (pending < shutdownEpoch)
                {
                    if (m_DeviceLostEpoch.CompareExchangeWeak(pending, shutdownEpoch,
                                                              std::memory_order_release, std::memory_order_relaxed))
                    {
                        break;
                    }
                }
            }

            VoiceHandle AcquireSlot(const AudioVoiceDesc& desc)
            {
                uint32_t index = 0;
                if (!m_FreeIndices.empty())
                {
                    index = m_FreeIndices.back();
                    m_FreeIndices.pop_back();
                }
                else
                {
                    index = static_cast<uint32_t>(m_Voices.size());
                    m_Voices.emplace_back();
                }

                ActiveVoiceRecord& record = m_Voices[index];
                if (!record.Mailbox)
                {
                    record.Mailbox = Core::Container::MakeUnique<AudioBackendEventMailbox>();
                    ++m_MailboxAllocationCount;
                }
                const VoiceHandle handle{index, record.Generation};
                record.Mailbox->Configure(handle, m_ShutdownEpoch);
                record.State = AudioVoiceState::Created;
                record.UserVolume = 1.0f;
                record.AcousticGain = 1.0f;
                record.MaxFrequencyRatio = std::exp2(desc.MaxPitchSemitones / 12.0f);
                return handle;
            }

            AudioResult CreateBackendVoice(VoiceHandle handle, const AudioPcmFormat& format, const AudioVoiceDesc& desc)
            {
                ActiveVoiceRecord& record = m_Voices[handle.Index];
                const AudioBackendVoiceDesc backendDesc{
                    .Format = format,
                    .MaxFrequencyRatio = record.MaxFrequencyRatio,
                    .OutputBus = desc.OutputBus,
                    .ReverbSendGain = desc.ReverbSendGain,
                    .bStreaming = record.bStreaming,
                };
                if (m_Backend->CreateVoice(handle, backendDesc, *record.Mailbox) != AudioResult::Success)
                {
                    ReleaseSlot(handle.Index);
                    return AudioResult::BackendFailure;
                }
                record.bBackendVoiceCreated = true;
                return AudioResult::Success;
            }

            AudioResult FinishVoiceSubmission(VoiceHandle handle, AudioResult result, VoiceHandle& outHandle)
            {
                if (result != AudioResult::Success)
                {
                    if (m_Backend->DestroyVoice(handle) == AudioResult::Success)
                    {
                        ReleaseSlot(handle.Index);
                    }
                    else
                    {
                        QuarantineSlot(handle.Index);
                    }
                    return AudioResult::BackendFailure;
                }
                ActiveVoiceRecord& record = m_Voices[handle.Index];
                record.State = AudioVoiceState::Submitted;
                record.bCountedActive = true;
                ++m_ActiveVoiceCount;
                outHandle = handle;
                return AudioResult::Success;
            }

            AudioResult FillStreamQueue(VoiceHandle handle, uint32_t queued)
            {
                ActiveVoiceRecord& record = m_Voices[handle.Index];
                while (queued < kAudioStreamQueueDepth && !record.StreamFeeder.IsFinished())
                {
#if NORVES_ENABLE_STATS
                    const int64_t beginTicks = Debug::FrameTimeline::NowTicks();
#endif
                    const AudioStreamChunk chunk = record.StreamFeeder.ProduceChunk();
#if NORVES_ENABLE_STATS
                    m_StreamDecodeTicks += static_cast<uint64_t>(Debug::FrameTimeline::NowTicks() - beginTicks);
#endif
                    if (m_Backend->SubmitVoiceChunk(handle, chunk.Bytes, chunk.bEndOfStream) != AudioResult::Success)
                    {
                        return AudioResult::BackendFailure;
                    }
                    ++queued;
                    record.bStreamUnderrun = false;
                }
                return AudioResult::Success;
            }

            void PumpStreams()
            {
                for (uint32_t index = 0; index < m_Voices.size(); ++index)
                {
                    ActiveVoiceRecord& record = m_Voices[index];
                    if (!record.bStreaming || record.bVoiceErrorHold || (record.State != AudioVoiceState::Submitted &&
                        record.State != AudioVoiceState::Playing && record.State != AudioVoiceState::Stopping))
                    {
                        continue;
                    }
                    const VoiceHandle handle{index, record.Generation};
                    uint32_t queued = 0;
                    if (m_Backend->GetVoiceQueuedBufferCount(handle, queued) != AudioResult::Success)
                    {
                        continue;
                    }
                    if (record.State == AudioVoiceState::Stopping)
                    {
                        // 停止とフラッシュの後、非最終チャンクの終了通知は届かないのでキューの残数で完了を判定する。
                        if (queued == 0)
                        {
                            record.State = AudioVoiceState::Drained;
                            record.bPaused = false;
                        }
                        continue;
                    }
                    if (record.StreamFeeder.IsFinished())
                    {
                        continue;
                    }
                    if (record.State == AudioVoiceState::Playing && !record.bPaused && queued == 0 && !record.bStreamUnderrun)
                    {
                        ++m_StreamUnderrunCount;
                        record.bStreamUnderrun = true;
                    }
                    if (FillStreamQueue(handle, queued) != AudioResult::Success)
                    {
                        if (record.State == AudioVoiceState::Submitted)
                        {
                            // 開始前は通知もキューの消費も起きず、Stopping では残数が 0 にならない。
                            // DestroyVoice で回収できるよう、ここで終端にする。
                            record.State = AudioVoiceState::Drained;
                            record.bPaused = false;
                        }
                        else if (StopVoice(handle) != AudioResult::Success)
                        {
                            QuarantineSlot(index);
                        }
                    }
                }
            }

            void ReleaseSlot(uint32_t index)
            {
                ActiveVoiceRecord& record = m_Voices[index];
                const bool bWasQuarantined = record.State == AudioVoiceState::Quarantined;
                record.Mailbox->Close();
                record.State = AudioVoiceState::Destroyed;
                record.Clip.reset();
                record.PcmPayload = Core::Asset::AssetBlob::Invalid();
                // デコーダは StreamPayload のバイト列を借りるため、先にデコーダを、後に写しと資源を手放す。
                record.StreamFeeder.Reset();
                record.StreamPayload = Core::Asset::AssetBlob::Invalid();
                record.Stream.reset();
                record.bStreaming = false;
                record.bStreamUnderrun = false;
                record.MaxFrequencyRatio = kDefaultMaxFrequencyRatio;
                record.bPaused = false;
                record.bSuspendPaused = false;
                record.bVoiceErrorHold = false;
                record.bBackendStarted = false;
                record.bBackendVoiceCreated = false;
                if (record.bCountedActive && m_ActiveVoiceCount > 0)
                {
                    --m_ActiveVoiceCount;
                }
                record.bCountedActive = false;
                if (m_QuarantinedVoiceCount > 0 && bWasQuarantined)
                {
                    --m_QuarantinedVoiceCount;
                }
                if (record.Generation == UINT32_MAX)
                {
                    record.bRetired = true;
                    return;
                }
                ++record.Generation;
                m_FreeIndices.push_back(index);
            }

            void QuarantineSlot(uint32_t index)
            {
                ActiveVoiceRecord& record = m_Voices[index];
                if (record.State != AudioVoiceState::Quarantined)
                {
                    record.State = AudioVoiceState::Quarantined;
                    record.bVoiceErrorHold = false;
                    record.bPaused = false;
                    record.bSuspendPaused = false;
                    record.bBackendStarted = false;
                    ++m_QuarantinedVoiceCount;
                }
                if (record.bCountedActive && m_ActiveVoiceCount > 0)
                {
                    --m_ActiveVoiceCount;
                }
                record.bCountedActive = false;
            }

            ActiveVoiceRecord* Resolve(VoiceHandle handle)
            {
                if (!handle.IsValid() || handle.Index >= m_Voices.size())
                {
                    return nullptr;
                }
                ActiveVoiceRecord& record = m_Voices[handle.Index];
                if (record.Generation != handle.Generation || record.State == AudioVoiceState::Destroyed)
                {
                    return nullptr;
                }
                return &record;
            }

            const ActiveVoiceRecord* Resolve(VoiceHandle handle) const
            {
                if (!handle.IsValid() || handle.Index >= m_Voices.size())
                {
                    return nullptr;
                }
                const ActiveVoiceRecord& record = m_Voices[handle.Index];
                if (record.Generation != handle.Generation || record.State == AudioVoiceState::Destroyed)
                {
                    return nullptr;
                }
                return &record;
            }

            void DrainEventsForShutdown()
            {
                for (ActiveVoiceRecord& record : m_Voices)
                {
                    if (record.Mailbox)
                    {
                        record.Mailbox->Close();
                    }
                }
            }

            [[nodiscard]] size_t GetPendingEventCount() const noexcept
            {
                size_t pendingEventCount = 0;
                for (const ActiveVoiceRecord& record : m_Voices)
                {
                    if (record.Mailbox && record.Mailbox->HasPendingEvent())
                    {
                        ++pendingEventCount;
                    }
                }
                return pendingEventCount;
            }

            Core::Container::TUniquePtr<IAudioBackend> m_Backend;
            AudioOcclusionUpdater m_Occlusion;
            const Core::Scene::AcousticTransmissionEvaluator* m_AcousticsEvaluator = nullptr;
            const ISoundSystem* m_SpatialVoiceSource = nullptr;
            std::chrono::steady_clock::time_point m_LastOcclusionTick{};
            bool m_bOcclusionClockStarted = false;
            Core::Container::VariableArray<ActiveVoiceRecord> m_Voices;
            Core::Container::VariableArray<uint32_t> m_FreeIndices;
            Thread::Atomic<uint32_t> m_InFlightCallbacks{0};
            Thread::Atomic<uint64_t> m_LateEventCount{0};
            Thread::Atomic<uint64_t> m_DroppedEventCount{0};
            Thread::Atomic<bool> m_bAcceptingEvents{false};
            uint64_t m_ShutdownEpoch = 0;
            Thread::Atomic<uint64_t> m_DeviceLostEpoch{0}; ///< 未処理の装置変更通知の最大世代。0 は通知なし。
            bool m_bReinitScheduled = false;
            std::chrono::steady_clock::time_point m_ReinitDeadline{};
            bool m_bNotifyRetryArmed = false; ///< 装置の変更通知の再登録を予約したか。
            std::chrono::steady_clock::time_point m_NotifyRetryDeadline{}; ///< 次に登録を試す時刻。
            bool m_bBackendSilent = false; ///< 作り直しに失敗し、音なしで次の通知を待っている。
            uint64_t m_BackendResetCount = 0;
            Thread::Atomic<uint64_t> m_StaleEventCount{0};
            uint32_t m_ActiveVoiceCount = 0;
            uint64_t m_StreamUnderrunCount = 0;
#if NORVES_ENABLE_STATS
            uint64_t m_StreamDecodeTicks = 0;
#endif
            uint32_t m_QuarantinedVoiceCount = 0;
            size_t m_MailboxAllocationCount = 0;
            bool m_bInitialized = false;
            bool m_bShutdown = false;
            bool m_bSuspended = false;
        };
    } // namespace

    Core::Container::TUniquePtr<IAudioService> CreateAudioServiceForBackend(
        Core::Container::TUniquePtr<IAudioBackend> backend)
    {
        if (!backend)
        {
            return {};
        }
        return Core::Container::MakeUnique<AudioService>(std::move(backend));
    }

    AudioOcclusionUpdater* GetAudioServiceOcclusion(IAudioService& service)
    {
        auto* concrete = dynamic_cast<AudioService*>(&service);
        return concrete ? &concrete->GetOcclusionUpdater() : nullptr;
    }

    void SetAudioServiceAcousticsEvaluator(IAudioService& service, const Core::Scene::AcousticTransmissionEvaluator* evaluator)
    {
        if (auto* concrete = dynamic_cast<AudioService*>(&service))
        {
            concrete->SetAcousticsEvaluator(evaluator);
        }
    }

    AudioResult SetAudioServiceSuspended(IAudioService& service, bool bSuspended)
    {
        auto* concrete = dynamic_cast<AudioService*>(&service);
        return concrete ? concrete->SetSuspended(bSuspended) : AudioResult::InvalidState;
    }

    uint64_t GetAudioServiceBackendResetCount(const IAudioService& service)
    {
        const auto* concrete = dynamic_cast<const AudioService*>(&service);
        return concrete ? concrete->GetBackendResetCount() : 0;
    }

    bool IsAudioServiceBackendReady(const IAudioService& service)
    {
        const auto* concrete = dynamic_cast<const AudioService*>(&service);
        return concrete && concrete->IsBackendReady();
    }

    void EnterAudioServiceSilentMode(IAudioService& service)
    {
        if (auto* concrete = dynamic_cast<AudioService*>(&service))
        {
            concrete->EnterSilentMode();
        }
    }

    void SetAudioServiceSpatialVoiceSource(IAudioService& service, const ISoundSystem* source)
    {
        if (auto* concrete = dynamic_cast<AudioService*>(&service))
        {
            concrete->SetSpatialVoiceSource(source);
        }
    }

    bool AudioServiceTestAccess::PrepareVoiceGenerationWrap(IAudioService& service, VoiceHandle& handle)
    {
        auto* concrete = dynamic_cast<AudioService*>(&service);
        if (concrete == nullptr)
        {
            return false;
        }
        ActiveVoiceRecord* record = concrete->Resolve(handle);
        if (record == nullptr || !record->Mailbox)
        {
            return false;
        }
        record->Generation = UINT32_MAX;
        handle.Generation = UINT32_MAX;
        record->Mailbox->Configure(handle, concrete->m_ShutdownEpoch);
        return true;
    }

    size_t AudioServiceTestAccess::GetVoiceSlotCount(const IAudioService& service)
    {
        const auto* concrete = dynamic_cast<const AudioService*>(&service);
        return concrete != nullptr ? concrete->m_Voices.size() : 0;
    }

    size_t AudioServiceTestAccess::GetMailboxAllocationCount(const IAudioService& service)
    {
        const auto* concrete = dynamic_cast<const AudioService*>(&service);
        return concrete != nullptr ? concrete->m_MailboxAllocationCount : 0;
    }
} // namespace NorvesLib::Modules::Audio::Private

// 音声サービスで共有するボイス、バス、再生形式の型を定義する。
#pragma once

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    enum class AudioResult : uint8_t
    {
        Success,
        AlreadyInState,
        InvalidState,
        StaleHandle,
        BackendFailure,
        // 論理サウンド層が再生要求を断ったときに使い、ボイス層では返さない。
        Rejected,
    };

    enum class AudioBusId : uint8_t
    {
        Master = 0,
        Se = 1,
        Ambient = 2,
        Music = 3,
        Ui = 4,
    };

    inline constexpr uint32_t kAudioBusCount = 5;

    enum class AudioVoiceState : uint8_t
    {
        Created = 0,
        Submitted = 1,
        Playing = 2,
        Stopping = 3,
        Drained = 4,
        Destroyed = 5,
        Quarantined = 6,
    };

    struct VoiceHandle
    {
        static constexpr uint32_t InvalidIndex = UINT32_MAX;

        uint32_t Index = InvalidIndex;
        uint32_t Generation = 0;

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Index != InvalidIndex && Generation != 0;
        }

        [[nodiscard]] constexpr bool operator==(const VoiceHandle& other) const noexcept
        {
            return Index == other.Index && Generation == other.Generation;
        }
    };

    inline constexpr float kVoiceAcousticMinGainDb = -120.0f;   ///< 遮蔽による利得の下限 (dB)。
    inline constexpr float kVoiceAcousticMinCutoffHz = 20.0f;   ///< ローパスの遮断周波数の下限 (Hz)。
    inline constexpr float kVoiceAcousticMaxCutoffHz = 20000.0f; ///< ローパスの遮断周波数の上限 (Hz)。
    inline constexpr float kVoiceLowpassOneOverQ = 1.0f;        ///< 遮蔽用ローパスの品質係数 Q の逆数。

    // 声ごとの遮蔽による利得 (dB、0 以下) とローパスの遮断周波数 (Hz)。
    struct VoiceAcousticParams
    {
        float TargetGainDb = 0.0f;
        float LowpassCutoffHz = kVoiceAcousticMaxCutoffHz;
    };

    struct AudioPcmFormat
    {
        uint32_t SampleRate = 0;
        uint16_t ChannelCount = 0;
        uint16_t BitsPerSample = 0;
        uint16_t BlockAlignment = 0;

        [[nodiscard]] constexpr bool IsSupported() const noexcept
        {
            return (SampleRate == 44100 || SampleRate == 48000) &&
                   (ChannelCount == 1 || ChannelCount == 2) &&
                   BitsPerSample == 16 &&
                   BlockAlignment == ChannelCount * sizeof(int16_t);
        }
    };

    struct AudioDiagnostics
    {
        uint32_t ActiveVoiceCount = 0;
        size_t PendingEventCount = 0;
        uint32_t InFlightCallbackCount = 0;
        uint64_t StaleEventCount = 0;
        uint64_t LateEventCount = 0;
        // 同じボイスの終端通知が処理待ちの間に、重複して届いた通知の数。
        uint64_t DroppedEventCount = 0;
        uint32_t QuarantinedVoiceCount = 0;
        // 論理サウンド層が数え、ボイス層では 0 のまま。
        uint64_t StolenVoiceCount = 0;
        uint64_t RejectedPlayCount = 0;
        uint64_t SuppressedByCooldownCount = 0;
        uint32_t VirtualVoiceCount = 0; ///< 現在休眠しているインスタンス数。
        uint64_t VirtualizeCount = 0; ///< 物理ボイスを手放して休眠に移った回数。
        uint64_t DevirtualizeCount = 0; ///< 休眠から物理ボイスへの復帰に成功した回数。
        uint64_t StreamUnderrunCount = 0; ///< ストリームの voice が再生中にキューを空にした回数(空になるたびに 1 回)。
        /// GameThread がストリームのチャンクの復号に使った累計時間（ナノ秒）。ボイス作成時の初回充填を含む。
        /// 前フレームとの差が 1 フレームの復号時間になる。開発ビルドでのみ計測し、Release では常に 0。
        uint64_t StreamDecodeNanoseconds = 0;
    };

    // サービスがボイス作成時に受け付けるピッチの上限（半音）。周波数比は 1024。
    inline constexpr float kAudioMaxVoicePitchSemitones = 120.0f;
    inline constexpr float kAudioMinVoiceFrequencyRatio = 1.0f / 1024.0f; ///< ボイスに適用する周波数比の下限。

    struct AudioVoiceDesc
    {
        bool bLoop = false;
        uint64_t LoopBeginFrame = 0;
        uint64_t LoopLengthFrames = 0;   // 0 はループ開始から末尾まで。
        uint64_t StartFrame = 0;
        float MaxPitchSemitones = 12.0f; // 上げられるピッチの上限。12 半音は周波数比 2.0。
        AudioBusId OutputBus = AudioBusId::Se; ///< 作成時の送り先のバス。
        float ReverbSendGain = 0.0f; ///< リバーブの submix への送りの線形倍率 [0, 1]。0 なら送らない。作成時だけ使う。
    };
} // namespace NorvesLib::Modules::Audio

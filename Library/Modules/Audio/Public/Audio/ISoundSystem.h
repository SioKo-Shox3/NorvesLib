#pragma once

#include "Audio/AudioSpatial.h"
#include "Audio/IAudioService.h"
#include "Audio/SoundBankTypes.h"
#include "Audio/SoundClip.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Scene/AcousticTransmission.h"
#include "Text/IdentityPool.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Modules::Audio
{
    using SoundId = Core::Identity;

    enum class SoundSpatialMode : uint8_t { TwoD, ThreeD };
    enum class SoundLoopMode : uint8_t { FromClip, Off, On };
    enum class SoundInstanceLimitPolicy : uint8_t { StopOldest, RejectNew };
    enum class SoundFadeCurve : uint8_t { Linear, EqualPower };
    enum class SoundCategory : uint8_t { Effect, Ambience };
    inline constexpr uint32_t kSoundCategoryCount = 2;

    struct SoundDefinition
    {
        SoundId Id;
        Core::Container::VariableArray<SoundClip> Clips;
        bool bStream = false; ///< すべてのクリップがストリームなら真。
        float VolumeDb = 0.0f;
        float VolumeJitterDb = 0.0f;
        float PitchJitterSemitones = 0.0f;
        SoundLoopMode LoopMode = SoundLoopMode::FromClip;
        bool bHasLoopRange = false; ///< 開始か長さを指定した場合は、値が 0 でも真。
        uint32_t LoopBeginFrame = 0;
        uint32_t LoopLengthFrames = 0;
        uint8_t Priority = 128; // 大きいほど残す。
        uint32_t MaxInstances = 0; // 0 は無制限。
        SoundInstanceLimitPolicy LimitPolicy = SoundInstanceLimitPolicy::StopOldest;
        uint32_t CooldownMs = 0;
        uint32_t DedupeWindowMs = 0;
        float DedupeRadius = 0.0f; // 0 は重複抑制なし。
        uint32_t FadeInMs = 0;
        uint32_t FadeOutMs = 0;
        SoundSpatialMode Spatial = SoundSpatialMode::TwoD;
        SoundCategory Category = SoundCategory::Effect;
        Core::Scene::ESoundClass SoundClass = Core::Scene::ESoundClass::Ambient; // 遮蔽の評価で使う音源の分類。
        float NoiseRadius = 0.0f; // GR75 用に値だけを保持する。
        Core::Container::String SourceRef; // 出所の記録。
        bool bHasBus = false; // バンクで bus を明示したときだけ真。
        AudioBusId Bus = AudioBusId::Se; // 明示した場合にボイスの送り先として最優先するバス。
        Core::Identity DuckTag; // ダッキングルールが照合するタグ。空ならタグなし。

        [[nodiscard]] bool ShouldLoop(const SoundClip& clip) const noexcept
        {
            return LoopMode == SoundLoopMode::On || (LoopMode == SoundLoopMode::FromClip && clip.HasLoop());
        }

        [[nodiscard]] bool HasStereoClip() const
        {
            for (const SoundClip& clip : Clips)
            {
                if (clip.IsValid() && clip.GetFormat().ChannelCount == 2)
                {
                    return true;
                }
            }
            return false;
        }
    };

    struct SoundInstanceHandle
    {
        static constexpr uint32_t InvalidIndex = UINT32_MAX;
        uint32_t Index = InvalidIndex;
        uint32_t Generation = 0;

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Index != InvalidIndex && Generation != 0;
        }

        [[nodiscard]] constexpr bool operator==(const SoundInstanceHandle& other) const noexcept
        {
            return Index == other.Index && Generation == other.Generation;
        }
    };

    /** 物理ボイスで鳴っている 3D の声 1 本の、遮蔽とリバーブの入力。値は直近の Update の時点のもの。 */
    struct AudioSpatialVoiceRecord
    {
        SoundInstanceHandle Instance;
        VoiceHandle Voice;
        Math::Vector3 EmitterPosition;
        Math::Vector3 ListenerPosition;
        AudioOcclusionMode OcclusionMode = AudioOcclusionMode::None;
        float RearHighFrequencyFactor = 1.0f; ///< AudioSpatialResult の背後の高域の係数。1 で減衰なし。
        Core::Scene::ESoundClass SoundClass = Core::Scene::ESoundClass::Ambient;
        uint8_t Priority = 128; ///< 大きいほど残す。
    };

    struct SoundFade
    {
        float Seconds = -1.0f; // 負は定義の既定値。
        SoundFadeCurve Curve = SoundFadeCurve::Linear;
    };

    struct SoundPlayParams
    {
        float Volume = 1.0f;
        float PitchSemitones = 0.0f;
        SoundFade FadeIn;
        uint64_t OwnerKey = 0; // 0 は持ち主なし。
        AudioSpatialization Spatialization = AudioSpatialization::None; ///< World3D なら PlayAt を 3D で鳴らす。
        AudioEmitterSpatialSettings Spatial; ///< World3D を指定したときの音源設定。
        Core::Identity DuckTag; ///< 空でなければ、定義の duck_tag の代わりにこのタグでダッキングの規則を照合する。
        /// 発生元の Entity。無効なら発生元なし。AI に音の出来事を渡すときに、発生元のコライダーを引くために使う。
        Core::EntityHandle SourceEntity;
    };

    struct SoundSystemDiagnostics
    {
        AudioDiagnostics Voice;
        uint32_t ActiveInstanceCount = 0;
        uint64_t SuppressedByDedupeCount = 0;
        uint64_t ClampedFadeCount = 0;
        float LastClampedFadeRequestedSeconds = 0.0f;
        float LastClampedFadeAppliedSeconds = 0.0f;
    };

    /** @brief GameThread 専用の、バックエンドに依存しない論理サウンド層。 */
    class ISoundSystem
    {
    public:
        virtual ~ISoundSystem() = default;
        /**
         * @brief GameThread で名前付きバンクを同期に読み込む。
         * @details ResolveAsset はファイル全体を読むため、GameMode の Enter かロード画面で呼ぶ。
         */
        virtual AudioResult LoadBank(const Core::Asset::AssetSystem& assets,
                                     Core::Container::AnsiStringView bankLogicalPath, SoundBankLoadReport& outReport) = 0;
        /** @brief GameThread でバンクの定義を外し、そのインスタンスを最短フェードで止める。 */
        virtual AudioResult UnloadBank(Core::Container::AnsiStringView bankLogicalPath) = 0;
        /**
         * @brief GameThread 専用。登録済みの定義を返す。見つからなければ nullptr を返す。
         * @details 指し先は、次に定義を登録・解除するか、バンクを読み込むか外すまで有効。
         */
        [[nodiscard]] virtual const SoundDefinition* FindDefinition(SoundId id) const = 0;
        virtual AudioResult PlayGlobal(SoundId id, const SoundPlayParams& params, SoundInstanceHandle& outHandle) = 0;
        virtual AudioResult PlayAt(SoundId id, const Math::Vector3& position, const SoundPlayParams& params, SoundInstanceHandle& outHandle) = 0;
        virtual AudioResult Stop(SoundInstanceHandle handle, const SoundFade& fade) = 0;
        virtual AudioResult StopOwner(uint64_t ownerKey, const SoundFade& fade) = 0;
        /**
         * @brief 持ち主を解放し、ループはフェード停止、ワンショットは持ち主を外して最後まで再生する。
         * @details 全てを停止する StopOwner と異なり、ワンショットは以後そのキーの停止対象にならない。
         * fade の Seconds が負の場合、ループごとの定義の既定フェードを使う。
         */
        virtual AudioResult ReleaseOwner(uint64_t ownerKey, const SoundFade& fade) = 0;
        virtual AudioResult SetVolume(SoundInstanceHandle handle, float volume) = 0;
        virtual AudioResult SetPitch(SoundInstanceHandle handle, float semitones) = 0;
        /**
         * @brief GameThread 専用。3D 音源の位置を次の Update で反映し、位置の差分と経過秒数から速度を求める。
         * @return 古いハンドルは StaleHandle、2D 音源・非有限の位置・ボイスの停止発行後は InvalidState。
         */
        virtual AudioResult SetEmitterPosition(SoundInstanceHandle handle, const Math::Vector3& position) = 0;
        /**
         * @brief false で呼び出し側の休眠要求を立て、true で外す。距離の条件と合わせて次の Update で切り替える。
         * GR75 は −55 dB 未満で休眠を求め、−52 dB を超えると解除する。IsAudible は休眠中も位置同期のため真を返す。
         * @return 古いハンドルは StaleHandle、停止要求後は InvalidState、同じ指定は AlreadyInState、変更時は Success。
         */
        virtual AudioResult SetInstanceAudible(SoundInstanceHandle handle, bool bAudible) = 0;
        [[nodiscard]] virtual bool IsPlaying(SoundInstanceHandle handle) const = 0;
        /**
         * ハンドルが有効で、物理ボイスに停止を発行するまでは真を返す。
         * フェードアウト中も真を返し、音源の位置同期を続けるかの判定に使う。
         */
        [[nodiscard]] virtual bool IsAudible(SoundInstanceHandle handle) const = 0;
        virtual void SetMasterVolume(float volume) = 0;
        [[nodiscard]] virtual float GetMasterVolume() const = 0;
        virtual void SetCategoryVolume(SoundCategory category, float volume) = 0;
        [[nodiscard]] virtual float GetCategoryVolume(SoundCategory category) const = 0;
        [[nodiscard]] virtual SoundSystemDiagnostics GetDiagnostics() const = 0;
        /**
         * @brief GameThread 専用。物理ボイスで鳴っている 3D の声を outVoices に詰める（先に空にする）。
         * @details 休眠中・停止を発行した後・2D の声は含めない。位置は直近の Update で反映したもので、
         * SetEmitterPosition の未反映の位置は次の Update の後に現れる。遮蔽の適用口へ渡すのは呼び手の役目。
         */
        virtual void GetSpatialVoices(Core::Container::VariableArray<AudioSpatialVoiceRecord>& outVoices) const = 0;
    };
} // namespace NorvesLib::Modules::Audio

// 環境入力から層のゲインを決めて環境音を鳴らすミキサーの実装を定める。
#pragma once

#include "Audio/AmbienceDefinition.h"
#include "Audio/AudioMixer.h"
#include "Random/Random.h"

namespace NorvesLib::Modules::Audio::Private
{
    class SoundSystem;

    /// ゾーンの上書き。bActive が偽なら上書きなし。
    struct AmbienceZoneOverride
    {
        bool bActive = false;
        float Indoor = 0.0f; ///< [0, 1]。
        bool bHasReverbPreset = false;
        AudioReverbPresetId ReverbPreset = AudioReverbPresetId::Outdoor;
        float TimeConstantSeconds = kAudioZoneDefaultTimeConstantSeconds; ///< 出入りの際に屋内度とリバーブを寄せる時定数（秒）。
    };

    /// 環境音の層とその再生状態を管理する。すべてのメソッドは GameThread 専用。
    class AmbienceMixerImpl final : public IAmbienceMixer, private IAmbienceSoundLookup
    {
    public:
        explicit AmbienceMixerImpl(uint32_t phaseSeed = kAmbiencePhaseSeed);
        AmbienceMixerImpl(const AmbienceMixerImpl&) = delete;
        AmbienceMixerImpl& operator=(const AmbienceMixerImpl&) = delete;

        /// 再生先を借りる。差し替え時は以前の再生先で全層を止める。
        void SetSoundSystem(SoundSystem* soundSystem);
        void SetReverbTarget(IAudioMixer* mixer);
        void SetListenerPosition(const Math::Vector3& position);
        void SetZoneOverride(const AmbienceZoneOverride& zone);
        void Update(float deltaSeconds);
        /// 層を止めて借用先を外し、定義と累積診断を保つ。
        void Shutdown();

        AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, AmbienceReloadReport& outReport) override;
        void SetEnvironmentSource(IAudioEnvironmentSource* source) override;
        void SetEnvironmentSample(const AudioEnvironmentSample& sample) override;
        AudioResult SnapTo(const AudioEnvironmentSample& sample, float fadeSeconds = kAmbienceDefaultSnapFadeSeconds) override;
        [[nodiscard]] bool HasActiveDefinition() const override;
        void GetLayerStates(Core::Container::VariableArray<AmbienceLayerState>& outStates) const override;
        [[nodiscard]] float GetEffectiveIndoor() const override;
        [[nodiscard]] AudioReverbEnvironment GetReverbEnvironment() const override;
        [[nodiscard]] AmbienceRuntimeDiagnostics GetDiagnostics() const override;

    private:
        struct Playback
        {
            SoundInstanceHandle Handle;
            bool bDormant = true;
            float PendingPhase = -1.0f; ///< 復帰まで保持する位相。負なら未抽選。
            float LastVolume = -1.0f; ///< 初回に必ず送るため有効範囲の外から始める。
            float LastPitch = -13.0f;
            bool bSendExact = false; ///< SnapTo のフェードが終わった Update から、送った音量とピッチが層の値にそろうまで真。
            float PreviousGain = -1.0f; ///< 前の Update のゲイン。初回は変わったとみなすため有効範囲の外から始める。
            float PreviousPitch = -13.0f; ///< 前の Update のピッチ（半音）。
            double RetryRemaining = 0.0;
            uint64_t FailedVersion = 0;
        };

        struct Layer
        {
            Playback Play;
            float TargetWeight = 0.0f;
            float SmoothedWeight = -1.0f; ///< 新しい層は最初の目標値で初期化する。
            float NormalizedGain = 0.0f;
            float HoldGain = 0.0f; ///< グループの全層が 0 の間の目標。保持に入った Update で一度だけ決める。
            float FadeStartGain = 0.0f;
            double FadeEnergy = 0.0;
            float Gain = 0.0f;
            float Pitch = 0.0f;
        };

        struct Group
        {
            size_t MemberCount = 0;
            double Norm = 0.0;
            double FadeEnergy = 0.0;
            float MaxWeight = 0.0f; ///< 平滑後の重みの最大。0 のときだけグループを無音とみなす。
            bool bHasHistory = true; ///< 再読込時には構成員全員の履歴を引き継げるか調べる。
            bool bHolding = false; ///< 全層 0 の保持中。各層の保持のゲインは正の重みに戻るまで決め直さない。
            bool bEnteringHold = false; ///< この Update で各層の保持のゲインとフェードの始点を決める。
        };

        struct BusFade
        {
            double Elapsed = 0.0;
            float Duration = 0.0f;
        };

        [[nodiscard]] AmbienceSoundInfo FindSound(SoundId id) const override;
        void ApplyPending();
        void UpdateWeights(const AudioEnvironmentSample& sample, float deltaSeconds);
        void UpdateGains(float deltaSeconds);
        void UpdatePlayback(const AmbienceLayerDefinition& definition, Layer& layer, float deltaSeconds, uint64_t version, bool bSnapFadeEnds);
        void UpdateReverb(float indoorTarget, float canopy, float blend);

        SoundSystem* m_SoundSystem = nullptr;
        IAudioMixer* m_ReverbTarget = nullptr;
        IAudioEnvironmentSource* m_Source = nullptr;
        Random::Generator m_Generator;
        AmbienceDefinition m_Active;
        AmbienceDefinition m_Pending;
        bool m_bHasActive = false;
        bool m_bHasPending = false;
        Core::Container::VariableArray<Layer> m_Layers;
        Core::Container::VariableArray<Group> m_Groups;
        BusFade m_BusFades[kAudioBusCount];
        bool m_bSnapPending = false;
        bool m_bSnapHold = false;
        double m_SnapHoldElapsed = 0.0;
        float m_SnapDuration = 0.0f;

        AudioEnvironmentSample m_Sample;
        /// SnapTo の標本。フェードが終わる Update まで各層の目標をこの標本から求める。
        AudioEnvironmentSample m_SnapSample;
        Math::Vector3 m_ListenerPosition;
        AmbienceZoneOverride m_Zone;
        float m_ZoneTimeConstant = kAudioZoneDefaultTimeConstantSeconds;
        float m_EffectiveIndoor = 0.0f;
        bool m_bHasEnvironment = false;
        AudioReverbEnvironment m_Reverb;
        AudioReverbEnvironment m_LastSentReverb;
        bool m_bSentReverb = false;
        AmbienceRuntimeDiagnostics m_Diagnostics;
    };
} // 名前空間 NorvesLib::Modules::Audio::Private

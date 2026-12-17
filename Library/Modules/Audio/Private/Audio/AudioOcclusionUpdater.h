// 声ごとの遮蔽を予算内で評価し、背後と遮蔽による高域の損失を一つのローパスに反映する。
#pragma once

#include "Audio/IAudioOcclusion.h"
#include "Audio/ISoundSystem.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::Audio
{
    class IAudioService;
}

namespace NorvesLib::Modules::Audio::Private
{
    struct AudioOcclusionSettings
    {
        uint32_t VoiceBudgetPerFrame = 4;           // 評価器の予算が無効なときに使う声数。
        float UpdateHz = 10.0f;                     // 評価器の頻度が無効なときに使う Hz。
        float SmoothingTimeConstantSeconds = 0.15f; // 平滑化の時定数（秒、暫定値）。
    };

    // GameThread で使用する。サービスと評価器は Tick の間だけ借りる。
    class AudioOcclusionUpdater final : public IAudioOcclusion
    {
    public:
        AudioResult TrackVoiceAcoustics(VoiceHandle handle, const Math::Vector3& sourcePosition,
                                        Core::Scene::ESoundClass soundClass, uint8_t priority) override;
        AudioResult SetVoiceSourcePosition(VoiceHandle handle, const Math::Vector3& sourcePosition) override;
        AudioResult UntrackVoice(VoiceHandle handle) override;
        // 次に 1 声以上を評価する更新で使うリスナーの位置を明示する。評価する声が無い更新では保留したままにする。
        void SetListenerPosition(const Math::Vector3& position) override;
        // 保留中の明示位置を取り消す。
        void ClearListenerPosition() override;
        [[nodiscard]] bool TryGetVoiceAcoustics(VoiceHandle handle, VoiceAcousticParams& outCurrent) const override;
        [[nodiscard]] AudioOcclusionDiagnostics GetDiagnostics() const override;

        // 明示位置がない更新で使うリスナーの位置と、その位置に対応する照会条件を保持する。
        void SetResolvedListenerPosition(const Math::Vector3& position, const Core::Scene::PhysicsQueryFilter& filter = {});
        // 解決した位置と照会条件をまとめて取り消す。
        void ClearResolvedListenerPosition();
        void SetSettings(const AudioOcclusionSettings& settings);
        [[nodiscard]] const AudioOcclusionSettings& GetSettings() const { return m_Settings; }
        void Tick(IAudioService& service, const Core::Scene::AcousticTransmissionEvaluator* evaluator, float deltaSeconds);
        void Reset();

    private:
        struct ListenerInput
        {
            Math::Vector3 Position;
            Core::Scene::PhysicsQueryFilter Filter{};
        };

        struct ApplyState
        {
            VoiceAcousticParams Current;        // 最後に送信に成功した値。再送待ちでも保持する。
            bool bApplied = false;              // 背後の処理だけの場合も含め、送信に成功したか。
            bool bAppliedWithOcclusion = false; // 評価した遮蔽を含む値の送信に成功したか。
            bool bRetryApply = false;           // 次の更新で閾値によらず再送するか。
        };

        struct RearVoice
        {
            VoiceHandle Handle;
            ApplyState Filter;
            float RearLossDb = 0.0f;
            bool bPresent = false;
        };

        struct TrackedVoice
        {
            VoiceHandle Handle;
            Math::Vector3 Source;
            Core::Scene::ESoundClass SoundClass = Core::Scene::ESoundClass::Voice;
            uint8_t Priority = 0;
            uint64_t RegistrationOrder = 0;
            double RegisteredSeconds = 0.0; // 初回評価の待ち時間を数え始める登録時刻。
            double LastEvaluatedSeconds = 0.0;
            bool bEvaluated = false;
            float TargetGainDb = 0.0f;
            float TargetHighFrequencyLossDb = 0.0f;
            float SmoothedGainDb = 0.0f;
            float SmoothedHighFrequencyLossDb = 0.0f;
            float RearLossDb = 0.0f;
            ApplyState Filter;
        };

        struct Candidate
        {
            size_t VoiceIndex;
            double Score;
        };

        size_t FindVoice(VoiceHandle handle) const;
        size_t FindRearVoice(VoiceHandle handle) const;
        bool IsExplicitlyUntracked(VoiceHandle handle) const;
        void UpdateRearLosses();
        // 評価の期限が来た声を予算内で選び、この更新のリスナー位置で評価し、評価した声の数を返す。
        size_t EvaluateDueVoices(const Core::Scene::AcousticTransmissionEvaluator& evaluator, const ListenerInput& listener);
        // 音源からリスナーまでの経路を評価し、声の目標値を更新する。
        void EvaluateVoice(TrackedVoice& voice, const Core::Scene::AcousticTransmissionEvaluator& evaluator,
                           const ListenerInput& listener);
        void SmoothAndApply(IAudioService& service, const Core::Scene::AcousticTransmissionEvaluator* evaluator, double alpha);

        AudioOcclusionSettings m_Settings;
        AudioOcclusionDiagnostics m_Diagnostics;
        Core::Container::VariableArray<TrackedVoice> m_Voices;
        Core::Container::VariableArray<Candidate> m_Candidates;
        Core::Container::VariableArray<AudioSpatialVoiceRecord> m_SpatialVoices;
        Core::Container::VariableArray<RearVoice> m_RearVoices; // 遮蔽を追跡せず、背後の損失だけを反映する声。
        // 明示的に追跡を外した世代は、再登録か再生終了まで背後の処理からも除く。
        Core::Container::VariableArray<VoiceHandle> m_ExplicitlyUntracked;
        ListenerInput m_ExplicitListener;        // 呼び手が明示した位置。照会条件は常に既定値。
        bool m_bExplicitListenerPending = false; // 明示位置が次の評価を待っているか。
        ListenerInput m_ResolvedListener;        // モジュールが解決した位置と照会条件。
        bool m_bResolvedListenerSet = false;      // 解決した位置が有効か。
        double m_ElapsedSeconds = 0.0;
        uint64_t m_NextRegistrationOrder = 0;
    };
}

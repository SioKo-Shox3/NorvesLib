// 四足の接地の印と移動距離から足音を送るコンポーネントを定義する。
#pragma once

#include "Audio/FootstepSystem.h"
#include "Component/AnimatorComponent.h"
#include "Container/FixedArray.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"

#include <limits>

namespace Game::Gameplay::Audio
{
    struct QuadrupedFootstepDiagnostics
    {
        uint64_t MarkerSubmittedCount = 0; ///< 接地の印から送信した件数。
        uint64_t PhaseSubmittedCount = 0;  ///< 移動距離から送信した件数。
        uint64_t SubmitFailedCount = 0;    ///< 上の送信のうち、足音システムが失敗を返した件数。
    };

    /// GameThread 専用。同じ Entity の Animator とメッシュから歩様と足先の位置を読む。
    class QuadrupedFootstepComponent : public NorvesLib::Core::Component::Component
    {
        REFLECTION_CLASS(QuadrupedFootstepComponent, NorvesLib::Core::Component::Component)

    public:
        QuadrupedFootstepComponent();
        explicit QuadrupedFootstepComponent(const NorvesLib::Core::FieldInitializer* initializer);
        explicit QuadrupedFootstepComponent(const NorvesLib::Core::IUnknown* sourceObject);
        ~QuadrupedFootstepComponent() override;

        void BeginPlay() override;
        void EndPlay() override;
        void Finalize() override;
        static void RegisterTick(NorvesLib::Core::World& world);

        /// 自身から親をたどっても有効な移動コンポーネントがない場合の歩幅を指定する。
        /// 四脚が一巡する距離（m）を歩様番号順に渡す。正の有限値が 4 個そろわなければ変更しない。
        [[nodiscard]] bool SetStrideLengths(NorvesLib::Core::Container::Span<const float> lengths);
        [[nodiscard]] const QuadrupedFootstepDiagnostics& GetDiagnostics() const { return m_Diagnostics; }

        PROPERTY(bool, Enabled)
        PROPERTY(float, MinSpeed)

    private:
        struct Subscription;
        struct Movement;
        struct MarkerRecord
        {
            uint64_t SourceGeneration = 0;
            uint64_t Batch = 0;
            double OffsetSeconds = 0.0;
            bool bValid = false;
        };
        struct MarkerThreshold
        {
            uint64_t MetadataRevision = 0;
            float MinWeight = std::numeric_limits<float>::infinity(); ///< 接地の印を送れない節は無限大。
        };

        void SetDefaults();
        NorvesLib::Core::Component::AnimatorComponent* BindEvents();
        void UnbindEvents();
        void OnEcsRowDetaching() override { UnbindEvents(); }
        void OnRemovingFromOwnerOutsideWorld() override { UnbindEvents(); }
        void OnAnimationEvent(const NorvesLib::Core::Animation::AnimEventInfo& event);
        Movement ReadMovement(const NorvesLib::Core::Component::AnimatorComponent* animator) const;
        void ClearMarkerRecords();
        void ResetFootfalls();
        bool CanSendFootDownEvent(const NorvesLib::Core::Component::AnimatorComponent* animator);
        void Tick(float dt);
        void SubmitFootfall(uint8_t footIndex, const Movement& movement, uint64_t& submittedCount);

        NorvesLib::Core::Container::TSharedPtr<Subscription> m_Subscription;
        NorvesLib::Core::Container::FixedArray<MarkerRecord, 4> m_LastMarkers;
        uint64_t m_LastMarkerGeneration = 0;
        uint64_t m_LastMarkerBatch = 0;
        NorvesLib::Core::Container::TWeakPtr<const NorvesLib::Core::Animation::AnimGraphData> m_MarkerGraph;
        NorvesLib::Core::Container::VariableArray<MarkerThreshold> m_MarkerThresholds;
        NorvesLib::Core::Component::AnimatorDebugSnapshot m_Snapshot;
        NorvesLib::Core::Container::FixedArray<float, 4> m_StrideLengths;
        NorvesLib::Modules::Audio::FootfallPhaseAccumulator m_Phase;
        NorvesLib::Math::Vector3 m_PreviousPosition;
        float m_WorldSpeed = 0.0f;
        uint8_t m_LastFoot = UINT8_MAX;
        uint8_t m_PhaseOffset = 0;
        uint8_t m_PhaseGait = 0;
        bool m_bHasPreviousPosition = false;
        bool m_bReceivedMarker = false;
        bool m_bUsingMarkers = false;
        QuadrupedFootstepDiagnostics m_Diagnostics;
    };
} // Game::Gameplay::Audio

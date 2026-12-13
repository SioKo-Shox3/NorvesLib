// 四足の接地の印と移動距離から足音を送るコンポーネントを定義する。
#pragma once

#include "Audio/FootstepSystem.h"
#include "Component/Component.h"
#include "Container/FixedArray.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"

namespace NorvesLib::Core::Animation
{
    struct AnimEventInfo;
} // NorvesLib::Core::Animation

namespace NorvesLib::Core::Component
{
    class AnimatorComponent;
} // NorvesLib::Core::Component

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

        /// 歩様番号順に、四脚が一巡する距離（m）を指定する。正の有限値が 4 個そろわなければ変更しない。
        [[nodiscard]] bool SetStrideLengths(NorvesLib::Core::Container::Span<const float> lengths);
        [[nodiscard]] const QuadrupedFootstepDiagnostics& GetDiagnostics() const { return m_Diagnostics; }

        PROPERTY(bool, Enabled)
        PROPERTY(float, MarkerTimeoutSeconds)
        PROPERTY(float, MinSpeed)

    private:
        struct Subscription;

        void SetDefaults();
        NorvesLib::Core::Component::AnimatorComponent* BindEvents();
        void UnbindEvents();
        void OnEcsRowDetaching() override { UnbindEvents(); }
        void OnRemovingFromOwnerOutsideWorld() override { UnbindEvents(); }
        void OnAnimationEvent(const NorvesLib::Core::Animation::AnimEventInfo& event);
        void Tick(float dt);
        void SubmitFootfall(uint8_t footIndex, uint8_t gaitId, uint64_t& submittedCount);

        NorvesLib::Core::Container::TSharedPtr<Subscription> m_Subscription;
        NorvesLib::Core::Container::FixedArray<float, 4> m_StrideLengths;
        NorvesLib::Modules::Audio::FootfallPhaseAccumulator m_Phase;
        NorvesLib::Math::Vector3 m_PreviousPosition;
        float m_Speed = 0.0f;
        float m_SecondsSinceMarker = 0.0f;
        uint8_t m_PhaseGait = 0;
        bool m_bHasPreviousPosition = false;
        bool m_bReceivedMarker = false;
        QuadrupedFootstepDiagnostics m_Diagnostics;
    };
} // Game::Gameplay::Audio

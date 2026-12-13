// 四足の接地の印を足音に変換し、印が途切れたときは水平移動の距離から接地を求める。
#include "QuadrupedFootstepComponent.h"

#include "Animation/AnimationEvents.h"
#include "Audio/IAudioModule.h"
#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Delegate/Delegate.h"
#include "Locomotion/QuadrupedLocomotionParams.h"
#include "Module/ModuleRegistry.h"
#include "Object/World.h"

#include <algorithm>
#include <cmath>

namespace Game::Gameplay::Audio
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    namespace AudioModule = NorvesLib::Modules::Audio;
    using namespace Core::literals;
    using Core::Component::AnimatorComponent;

    namespace
    {
        struct Foot
        {
            Core::Identity DownEvent;
            Core::Identity Socket;
        };

        const Core::Container::FixedArray<Foot, 4> Feet = {
            {"Foot.LF.Down"_id, "Toe.LF"_id},
            {"Foot.RF.Down"_id, "Toe.RF"_id},
            {"Foot.LH.Down"_id, "Toe.LH"_id},
            {"Foot.RH.Down"_id, "Toe.RH"_id}};
        const Core::Container::FixedArray<uint8_t, 4> PhaseOrder = {2, 0, 3, 1}; // LH → LF → RH → RF
        constexpr Core::Locomotion::QuadrupedLocomotionParams DefaultParams{};

        uint8_t ReadGaitId(const AnimatorComponent* animator)
        {
            int32_t gait = 0;
            if (!animator || !animator->GetInt(animator->FindParam("GaitId"_id), gait))
            {
                return 0;
            }
            return static_cast<uint8_t>(std::clamp(gait, 0, 255));
        }

        // 音声には元の歩様番号を渡し、表にない歩様の歩幅と最高速度には先頭の値を使う。
        size_t GaitIndex(uint8_t gaitId)
        {
            return gaitId < 4 ? gaitId : 0;
        }
    } // 脚と歩様の対応

    IMPLEMENT_CLASS(QuadrupedFootstepComponent, Core::Component::Component)

    struct QuadrupedFootstepComponent::Subscription
    {
        uint64_t AnimatorId = 0;
        Core::Delegate<void, const Core::Animation::AnimEventInfo&> Handler;
    };

    QuadrupedFootstepComponent::QuadrupedFootstepComponent()
    {
        SetDefaults();
    }

    QuadrupedFootstepComponent::QuadrupedFootstepComponent(const Core::FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    QuadrupedFootstepComponent::QuadrupedFootstepComponent(const Core::IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    QuadrupedFootstepComponent::~QuadrupedFootstepComponent()
    {
        UnbindEvents();
    }

    void QuadrupedFootstepComponent::SetDefaults()
    {
        getEnabled() = true;
        getMarkerTimeoutSeconds() = 1.0f;
        getMinSpeed() = 0.2f;
        for (size_t i = 0; i < m_StrideLengths.size(); ++i)
        {
            m_StrideLengths[i] = DefaultParams.Gaits[i].StrideLength;
        }
        SetTickGroup(Core::Component::ETickGroup::PostPhysics);
    }

    bool QuadrupedFootstepComponent::SetStrideLengths(Core::Container::Span<const float> lengths)
    {
        if (lengths.size() != m_StrideLengths.size() || !lengths.data())
        {
            return false;
        }
        for (float length : lengths)
        {
            if (!std::isfinite(length) || length <= 0.0f)
            {
                return false;
            }
        }
        std::copy(lengths.begin(), lengths.end(), m_StrideLengths.begin());
        return true;
    }

    void QuadrupedFootstepComponent::RegisterTick(Core::World& world)
    {
        // 姿勢の確定と印の配送、固定ステップが済んだ後に移動距離を読む。
        Core::Component::ComponentTickRegistration tick;
        tick.Name = "QuadrupedFootstep.PostPhysics";
        tick.Run = [](Component& component, float dt)
        {
            static_cast<QuadrupedFootstepComponent&>(component).Tick(dt);
        };
        tick.Reads.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsWorldTransform>().Type);
        world.RegisterComponentTick(StaticClass(), tick);
    }

    void QuadrupedFootstepComponent::BeginPlay()
    {
        if (bBegunPlay)
        {
            return;
        }
        Component::BeginPlay();
        m_bHasPreviousPosition = false;
        m_Speed = 0.0f;
        m_SecondsSinceMarker = 0.0f;
        m_bReceivedMarker = false;
        m_Phase.Reset();
        BindEvents();
    }

    void QuadrupedFootstepComponent::EndPlay()
    {
        UnbindEvents();
        Component::EndPlay();
    }

    void QuadrupedFootstepComponent::Finalize()
    {
        UnbindEvents();
        Component::Finalize();
    }

    AnimatorComponent* QuadrupedFootstepComponent::BindEvents()
    {
        auto* owner = GetOwner();
        auto* animator = owner ? owner->GetComponent<AnimatorComponent>() : nullptr;
        if (!animator || animator->IsPendingDestroy() || !animator->IsActive())
        {
            UnbindEvents();
            return nullptr;
        }
        if (Core::Container::IsValid(m_Subscription) && m_Subscription->AnimatorId == animator->GetComponentId())
        {
            return animator;
        }
        UnbindEvents();
        m_Subscription = Core::Container::MakeShared<Subscription>();
        m_Subscription->AnimatorId = animator->GetComponentId();
        // Animator は配送前に購読者を複製する。解除済みの複製からはこの Component に触れない。
        Core::Container::TWeakPtr<Subscription> weak = m_Subscription;
        m_Subscription->Handler.Bind([this, weak](const Core::Animation::AnimEventInfo& event)
        {
            if (!weak.expired())
            {
                OnAnimationEvent(event);
            }
        });
        animator->OnEvent.Add(m_Subscription->Handler);
        return animator;
    }

    void QuadrupedFootstepComponent::UnbindEvents()
    {
        if (Core::Container::IsNull(m_Subscription))
        {
            return;
        }
        if (auto* owner = GetOwner())
        {
            for (auto* inner : owner->GetInners())
            {
                auto* animator = Core::CastTo<AnimatorComponent>(inner);
                if (animator && animator->GetComponentId() == m_Subscription->AnimatorId)
                {
                    animator->OnEvent.Remove(m_Subscription->Handler);
                    break;
                }
            }
        }
        m_Subscription.reset();
    }

    void QuadrupedFootstepComponent::OnAnimationEvent(const Core::Animation::AnimEventInfo& event)
    {
        using Core::Animation::AnimEventKind;
        if (event.bInterrupted || (event.Kind != AnimEventKind::Point && event.Kind != AnimEventKind::Begin) ||
            !bBegunPlay || !Enabled || !IsActive() || IsPendingDestroy())
        {
            return;
        }

        for (uint8_t i = 0; i < Feet.size(); ++i)
        {
            if (event.Name == Feet[i].DownEvent)
            {
                const auto* animator = GetOwner()->GetComponent<AnimatorComponent>();
                if (!animator || animator->GetComponentId() != m_Subscription->AnimatorId ||
                    animator->IsPendingDestroy() || !animator->IsActive())
                {
                    return;
                }
                m_SecondsSinceMarker = 0.0f;
                m_bReceivedMarker = true;
                m_Phase.Reset();
                // 印は PostPhysics より先に届くので、直近の Tick で求めた速さを使う。
                SubmitFootfall(i, ReadGaitId(animator), m_Diagnostics.MarkerSubmittedCount);
                return;
            }
        }
    }

    void QuadrupedFootstepComponent::Tick(float dt)
    {
        auto* owner = GetOwner();
        if (!bBegunPlay || !owner)
        {
            return;
        }
        const auto* animator = BindEvents();

        const auto position = owner->GetWorldTransform().position;
        Math::Vector3 velocity;
        const bool bValidDelta = dt > 0.0f && std::isfinite(dt);
        if (m_bHasPreviousPosition && bValidDelta)
        {
            velocity = (position - m_PreviousPosition) / dt;
            velocity.y = 0.0f;
        }
        m_PreviousPosition = position;
        m_bHasPreviousPosition = true;
        m_Speed = velocity.Length();

        // 印の届いたフレームの移動は二重に数えない。無効中の移動も再開時に持ち越さない。
        if (m_bReceivedMarker)
        {
            m_bReceivedMarker = false;
            return;
        }
        if (!Enabled)
        {
            m_SecondsSinceMarker = 0.0f;
            m_Phase.Reset();
            return;
        }
        if (!bValidDelta)
        {
            return;
        }
        m_SecondsSinceMarker += dt;
        if (m_SecondsSinceMarker < MarkerTimeoutSeconds)
        {
            return;
        }

        const uint8_t gaitId = ReadGaitId(animator);
        // 歩様の歩幅は四脚が一巡する距離。位相には隣り合う接地の間隔を渡す。
        const float interval = m_StrideLengths[GaitIndex(gaitId)] / 4.0f;
        const auto& settings = m_Phase.GetSettings();
        if (m_PhaseGait != gaitId || settings.FootCount != 4 ||
            settings.StrideLength != interval || settings.MinSpeed != MinSpeed)
        {
            m_Phase = AudioModule::FootfallPhaseAccumulator({interval, MinSpeed, 4});
            m_PhaseGait = gaitId;
        }

        Core::Container::FixedArray<uint8_t, 64> steps;
        const auto count = m_Phase.Advance(velocity, dt, steps);
        for (uint32_t i = 0; i < count; ++i)
        {
            SubmitFootfall(PhaseOrder[steps[i]], gaitId, m_Diagnostics.PhaseSubmittedCount);
        }
    }

    void QuadrupedFootstepComponent::SubmitFootfall(uint8_t footIndex, uint8_t gaitId, uint64_t& submittedCount)
    {
        auto* owner = GetOwner();
        if (!Enabled || !owner || !owner->IsActiveInHierarchy())
        {
            return;
        }
        auto* audio = AudioModule::FindAudioModule(Core::Module::GetModuleRegistry());
        auto* system = audio ? audio->GetFootstepSystem() : nullptr;
        if (!system)
        {
            return;
        }

        AudioModule::FootfallEvent event;
        event.Entity = owner->GetEntityHandle();
        event.FootIndex = footIndex;
        const auto* mesh = owner->GetComponent<Core::Component::SkinnedMeshComponent>();
        Math::Transform toe;
        if (mesh && mesh->IsActive() && !mesh->IsPendingDestroy() &&
            mesh->GetSocketWorldTransform(Feet[footIndex].Socket, toe))
        {
            event.Position = toe.position;
        }
        else
        {
            event.Position = owner->GetWorldTransform().position;
        }
        event.Speed = m_Speed;
        event.GaitId = gaitId;
        const float speedMax = DefaultParams.Gaits[GaitIndex(gaitId)].SpeedMax;
        event.Intensity = std::clamp(0.35f + 0.65f * m_Speed / speedMax, 0.0f, 1.0f);

        ++submittedCount;
        if (system->SubmitFootfall(event) != AudioModule::AudioResult::Success)
        {
            ++m_Diagnostics.SubmitFailedCount;
        }
    }
} // Game::Gameplay::Audio

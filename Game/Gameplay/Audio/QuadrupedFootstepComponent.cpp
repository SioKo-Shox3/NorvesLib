// 四足の接地の印を足音に変換し、印がないときや途切れたときは移動距離から接地を求める。
#include "QuadrupedFootstepComponent.h"

#include "Animation/AnimationEvents.h"
#include "Audio/IAudioModule.h"
#include "Component/SkinnedMeshComponent.h"
#include "Delegate/Delegate.h"
#include "Gameplay/Locomotion/QuadrupedLocomotionComponent.h"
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

        bool HasFootDownEvent(const Core::Animation::AnimGraphData& graph, const Core::Animation::AnimGraphNode& node)
        {
            if (node.Kind != Core::Animation::AnimNodeKind::Clip || node.Clip >= graph.Clips.size() ||
                !graph.Clips[node.Clip])
            {
                return false;
            }
            const auto& metadata = graph.Clips[node.Clip]->GetClipMetadata();
            const auto isFootDown = [](const auto& entry)
            {
                return std::any_of(Feet.begin(), Feet.end(),
                                   [&](const Foot& foot) { return entry.Name == foot.DownEvent; });
            };
            return std::any_of(metadata.Events.begin(), metadata.Events.end(), isFootDown) ||
                   (node.bMarkerEvents && std::any_of(metadata.Markers.begin(), metadata.Markers.end(), isFootDown));
        }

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

    struct QuadrupedFootstepComponent::Movement
    {
        uint8_t GaitId;
        float Speed;
        float StrideLength;
        float SpeedMax;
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
        // 最初の Tick までの移動も距離に含める。
        const auto* owner = GetOwner();
        m_bHasPreviousPosition = owner != nullptr;
        if (owner)
        {
            m_PreviousPosition = owner->EvaluateWorldTransform().position;
        }
        m_WorldSpeed = 0.0f;
        m_bUsingMarkers = false;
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
                SubmitFootfall(i, ReadMovement(animator), m_Diagnostics.MarkerSubmittedCount);
                return;
            }
        }
    }

    QuadrupedFootstepComponent::Movement QuadrupedFootstepComponent::ReadMovement(const AnimatorComponent* animator) const
    {
        const uint8_t gaitId = ReadGaitId(animator);
        const size_t index = GaitIndex(gaitId);
        // 見た目の Entity から親をたどり、最も近い有効な移動コンポーネントを使う。
        for (const auto* entity = GetOwner(); entity; entity = entity->GetParentEntity())
        {
            const auto* locomotion = entity->GetComponent<QuadrupedLocomotionComponent>();
            if (locomotion && locomotion->IsActive() && !locomotion->IsPendingDestroy())
            {
                const auto& output = locomotion->GetOutput();
                const auto& gait = locomotion->GetParams().Gaits[index];
                return {gaitId, output.bGrounded ? output.Speed : 0.0f, gait.StrideLength, gait.SpeedMax};
            }
        }
        // 印は PostPhysics より先に届くので、位置の差分には直近の Tick の値を使う。
        return {gaitId, m_WorldSpeed, m_StrideLengths[index], DefaultParams.Gaits[index].SpeedMax};
    }

    bool QuadrupedFootstepComponent::DominantClipHasMarkers(const AnimatorComponent* animator)
    {
        if (!animator || !animator->GetGraph())
        {
            return false;
        }
        const auto& graph = animator->GetGraph()->GetData();
        if (!graph)
        {
            return false;
        }
        if (m_MarkerGraph.lock() != graph)
        {
            m_ClipHasMarkers.resize(graph->Nodes.size());
            for (size_t i = 0; i < graph->Nodes.size(); ++i)
            {
                m_ClipHasMarkers[i] = HasFootDownEvent(*graph, graph->Nodes[i]);
            }
            m_MarkerGraph = graph;
        }

        animator->BuildDebugSnapshot(m_Snapshot);
        if (!m_Snapshot.bReady || m_Snapshot.Nodes.size() != m_ClipHasMarkers.size())
        {
            return false;
        }
        // 重みには親からの寄与も含まれる。同じ重みなら先に並ぶクリップを選ぶ。
        float maxWeight = 0.0f;
        bool bHasMarkers = false;
        for (size_t i = 0; i < m_Snapshot.Nodes.size(); ++i)
        {
            const float weight = m_Snapshot.Nodes[i].Weight;
            if (weight > maxWeight && graph->Nodes[i].Kind == Core::Animation::AnimNodeKind::Clip)
            {
                maxWeight = weight;
                bHasMarkers = m_ClipHasMarkers[i] != 0;
            }
        }
        return bHasMarkers;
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
        m_WorldSpeed = 0.0f;
        const bool bValidDelta = dt > 0.0f && std::isfinite(dt);
        if (m_bHasPreviousPosition && bValidDelta)
        {
            auto velocity = (position - m_PreviousPosition) / dt;
            velocity.y = 0.0f;
            m_WorldSpeed = velocity.Length();
        }
        m_PreviousPosition = position;
        m_bHasPreviousPosition = true;

        if (!Enabled)
        {
            m_bReceivedMarker = false;
            m_bUsingMarkers = false;
            m_SecondsSinceMarker = 0.0f;
            m_Phase.Reset();
            return;
        }

        const bool bHasMarkers = DominantClipHasMarkers(animator);
        // 印の届いたフレームの移動は二重に数えない。
        if (m_bReceivedMarker)
        {
            m_bReceivedMarker = false;
            m_bUsingMarkers = bHasMarkers;
            return;
        }
        if (!bValidDelta)
        {
            return;
        }

        const auto movement = ReadMovement(animator);
        // 印があるクリップで移動を続けている間だけ、印の途切れを監視する。
        if (bHasMarkers && movement.Speed >= MinSpeed)
        {
            m_SecondsSinceMarker += dt;
        }
        else
        {
            m_SecondsSinceMarker = 0.0f;
        }
        if (bHasMarkers && m_SecondsSinceMarker < MarkerTimeoutSeconds)
        {
            m_bUsingMarkers = true;
            return;
        }
        if (m_bUsingMarkers)
        {
            m_Phase.Reset();
            m_bUsingMarkers = false;
        }

        const uint8_t gaitId = movement.GaitId;
        // 歩様の歩幅は四脚が一巡する距離。位相には隣り合う接地の間隔を渡す。
        const float interval = movement.StrideLength / 4.0f;
        const auto& settings = m_Phase.GetSettings();
        if (m_PhaseGait != gaitId || settings.FootCount != 4 ||
            settings.StrideLength != interval || settings.MinSpeed != MinSpeed)
        {
            m_Phase = AudioModule::FootfallPhaseAccumulator({interval, MinSpeed, 4});
            m_PhaseGait = gaitId;
        }

        Core::Container::FixedArray<uint8_t, 64> steps;
        const auto count = m_Phase.Advance(Math::Vector3(movement.Speed, 0.0f, 0.0f), dt, steps);
        for (uint32_t i = 0; i < count; ++i)
        {
            SubmitFootfall(PhaseOrder[steps[i]], movement, m_Diagnostics.PhaseSubmittedCount);
        }
    }

    void QuadrupedFootstepComponent::SubmitFootfall(uint8_t footIndex, const Movement& movement, uint64_t& submittedCount)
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
        event.Speed = movement.Speed;
        event.GaitId = movement.GaitId;
        event.Intensity = 0.35f;
        if (std::isfinite(movement.SpeedMax) && movement.SpeedMax > 0.0f)
        {
            event.Intensity = std::clamp(0.35f + 0.65f * movement.Speed / movement.SpeedMax, 0.0f, 1.0f);
        }

        ++submittedCount;
        if (system->SubmitFootfall(event) != AudioModule::AudioResult::Success)
        {
            ++m_Diagnostics.SubmitFailedCount;
        }
    }
} // Game::Gameplay::Audio

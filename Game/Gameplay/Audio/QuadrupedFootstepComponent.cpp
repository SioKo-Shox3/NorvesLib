// 四足の接地の印を足音に変換し、印を送れるクリップがないときだけ移動距離から接地を求める。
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
        // 同期グループの重複を除く AnimationEventQueue::Enqueue と同じ幅。
        constexpr double SameFootDownSeconds = 1e-4;

        float FootDownMinWeight(const Core::Animation::ClipMetadata& metadata, bool bMarkerEvents)
        {
            const auto isFootDown = [](const auto& entry)
            {
                return std::any_of(Feet.begin(), Feet.end(),
                                   [&](const Foot& foot) { return entry.Name == foot.DownEvent; });
            };
            float minWeight = std::numeric_limits<float>::infinity();
            for (const auto& event : metadata.Events)
            {
                if (isFootDown(event))
                {
                    minWeight = std::min(minWeight, event.MinWeight);
                }
            }
            if (bMarkerEvents && std::any_of(metadata.Markers.begin(), metadata.Markers.end(), isFootDown))
            {
                minWeight = std::min(minWeight, Core::Animation::AnimEvent{}.MinWeight);
            }
            return minWeight;
        }

        uint8_t NextPhaseOffset(uint8_t lastFoot)
        {
            for (size_t i = 0; i < PhaseOrder.size(); ++i)
            {
                if (PhaseOrder[i] == lastFoot)
                {
                    return static_cast<uint8_t>((i + 1) % PhaseOrder.size());
                }
            }
            return 0;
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
        ResetFootfalls();
        BindEvents();
    }

    void QuadrupedFootstepComponent::ClearMarkerRecords()
    {
        m_LastMarkers.fill(MarkerRecord{});
        m_LastMarkerGeneration = 0;
        m_LastMarkerBatch = 0;
    }

    void QuadrupedFootstepComponent::ResetFootfalls()
    {
        ClearMarkerRecords();
        m_bUsingMarkers = false;
        m_bReceivedMarker = false;
        m_LastFoot = UINT8_MAX;
        m_PhaseOffset = 0;
        m_Phase.Reset();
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
        ClearMarkerRecords();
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
        ClearMarkerRecords();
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

                // グラフを差し替えたり取り外したりすると Animator の世代が進み、
                // 作り直したイベント列では更新番号を 1 から数え直す。
                // 世代が変われば、更新番号と時刻が前の記録と同じでも別の接地として扱う。
                const uint64_t sourceGeneration = animator->GetRootMotionFrame().SourceGeneration;
                if (sourceGeneration != m_LastMarkerGeneration || event.Batch < m_LastMarkerBatch)
                {
                    ClearMarkerRecords();
                }
                m_LastMarkerGeneration = sourceGeneration;
                m_LastMarkerBatch = event.Batch;

                auto& record = m_LastMarkers[i];
                if (record.bValid && record.SourceGeneration == sourceGeneration && record.Batch == event.Batch &&
                    std::fabs(record.OffsetSeconds - event.OffsetSeconds) <= SameFootDownSeconds)
                {
                    return;
                }
                record = {sourceGeneration, event.Batch, event.OffsetSeconds, true};
                m_LastFoot = i;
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

    bool QuadrupedFootstepComponent::CanSendFootDownEvent(const AnimatorComponent* animator)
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
        const bool bGraphChanged = m_MarkerGraph.lock() != graph;
        if (bGraphChanged)
        {
            m_MarkerThresholds.clear();
            m_MarkerThresholds.resize(graph->Nodes.size());
            m_MarkerGraph = graph;
        }

        // 同じクリップを使う節でも、マーカーをイベントとして送る設定は節ごとに異なる。
        for (size_t i = 0; i < graph->Nodes.size(); ++i)
        {
            const auto& node = graph->Nodes[i];
            if (node.Kind != Core::Animation::AnimNodeKind::Clip || node.Clip >= graph->Clips.size() ||
                !graph->Clips[node.Clip])
            {
                continue;
            }
            const auto& clip = *graph->Clips[node.Clip];
            const auto revision = clip.GetMetadataRevision();
            auto& threshold = m_MarkerThresholds[i];
            if (bGraphChanged || threshold.MetadataRevision != revision)
            {
                threshold.MetadataRevision = revision;
                threshold.MinWeight = FootDownMinWeight(clip.GetClipMetadata(), node.bMarkerEvents);
            }
        }

        animator->BuildDebugSnapshot(m_Snapshot);
        if (!m_Snapshot.bReady || m_Snapshot.Nodes.size() != m_MarkerThresholds.size())
        {
            return false;
        }
        for (size_t i = 0; i < m_Snapshot.Nodes.size(); ++i)
        {
            const float weight = m_Snapshot.Nodes[i].Weight;
            if (weight > 0.0f && weight >= m_MarkerThresholds[i].MinWeight)
            {
                return true;
            }
        }
        return false;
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
            ResetFootfalls();
            return;
        }

        // 印の配送後に重みやメタデータが変わっても、同じフレームの移動を二重に数えない。
        if (CanSendFootDownEvent(animator) || m_bReceivedMarker)
        {
            m_bReceivedMarker = false;
            m_bUsingMarkers = true;
            m_Phase.Reset();
            return;
        }
        if (!bValidDelta)
        {
            return;
        }

        const auto movement = ReadMovement(animator);
        const uint8_t gaitId = movement.GaitId;
        // 歩様の歩幅は四脚が一巡する距離。位相には隣り合う接地の間隔を渡す。
        const float interval = movement.StrideLength / 4.0f;
        const auto& settings = m_Phase.GetSettings();
        const bool bRebuildPhase = m_PhaseGait != gaitId || settings.FootCount != 4 ||
                                   settings.StrideLength != interval || settings.MinSpeed != MinSpeed;
        if (bRebuildPhase)
        {
            m_Phase = AudioModule::FootfallPhaseAccumulator({interval, MinSpeed, 4});
            m_PhaseGait = gaitId;
        }
        if (m_bUsingMarkers || bRebuildPhase)
        {
            // 位相の出力は 0 に戻るので、最後に送った脚の次から再開する。
            m_PhaseOffset = NextPhaseOffset(m_LastFoot);
            m_bUsingMarkers = false;
        }

        Core::Container::FixedArray<uint8_t, 64> steps;
        const auto count = m_Phase.Advance(Math::Vector3(movement.Speed, 0.0f, 0.0f), dt, steps);
        for (uint32_t i = 0; i < count; ++i)
        {
            m_LastFoot = PhaseOrder[(steps[i] + m_PhaseOffset) % PhaseOrder.size()];
            SubmitFootfall(m_LastFoot, movement, m_Diagnostics.PhaseSubmittedCount);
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

#include "Component/GhostPoseComponent.h"

#include "Animation/SkeletalAssetResource.h"
#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Component
{
    namespace
    {
        Math::Matrix4x4 LoadMeshNodeGlobalTransform(const Container::FixedArray<float, 16>& values)
        {
            return Math::Matrix4x4(
                values[0], values[1], values[2], values[3],
                values[4], values[5], values[6], values[7],
                values[8], values[9], values[10], values[11],
                values[12], values[13], values[14], values[15]);
        }

        void ResetLocalTransform(Entity& entity)
        {
            entity.SetLocalPosition(Math::Vector3::Zero);
            entity.SetLocalRotation(Math::Quaternion::Identity);
            entity.SetLocalScale(Math::Vector3::One);
        }

        bool CopyGhostMaterials(const SkinnedMeshComponent& source, Rendering::MaterialHandle slotZero,
                                SkinnedMeshComponent& ghost)
        {
            // スロット 0 の有効値を共通材質にし、異なるスロットだけ上書きする。
            ghost.SetMaterial(slotZero);
            const uint32_t slotCount = source.GetMaterialSlotCount();
            for (uint32_t slot = 1; slot < slotCount; ++slot)
            {
                Rendering::MaterialHandle material;
                if (!source.TryGetSlotMaterial(slot, material) ||
                    !ghost.SetSlotMaterial(slot, material == slotZero ? Rendering::MaterialHandle{} : material))
                {
                    return false;
                }
            }
            for (uint32_t index = 0; index < Rendering::ShadingParamCount; ++index)
            {
                ghost.SetShadingParams(index, source.GetShadingParams(index));
            }
            return true;
        }

        World* GetGhostRemovalWorld(Entity* owner)
        {
            World* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
            return world && !world->IsFinalizing() ? world : nullptr;
        }
    } // namespace

    IMPLEMENT_CLASS(GhostPoseComponent, Component)

    GhostPoseComponent::GhostPoseComponent()
        : Component()
    {
        SetDefaults();
    }

    GhostPoseComponent::GhostPoseComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    GhostPoseComponent::GhostPoseComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    GhostPoseComponent::~GhostPoseComponent() = default;

    void GhostPoseComponent::SetDefaults()
    {
        Mode = GhostPoseMode::ClipTimes;
        StageCount = 4;
        ClipName = Container::String{};
        ClipStartSeconds = 0.0f;
        ClipEndSeconds = -1.0f;
        TimeDistributionExponent = 1.0f;
        HistoryIntervalSeconds = 0.05f;
        OpacityNear = 0.5f;
        OpacityFar = 0.1f;
        OpacityCurveExponent = 1.0f;
        TriangleBudget = 200000;
        SetTickGroup(ETickGroup::Animation);
        SetTickPriority(100);
    }

    void GhostPoseComponent::Initialize()
    {
        Component::Initialize();
    }

    void GhostPoseComponent::Finalize()
    {
        DestroyGhosts();
        ClearScheduledPoses();
        m_LocalPose.clear();
        m_SkeletalAsset.reset();
        Component::Finalize();
    }

    void GhostPoseComponent::BeginPlay()
    {
        Component::BeginPlay();

        Entity* owner = GetOwner();
        World* world = owner ? owner->GetWorld() : nullptr;
        if (world && !world->FindComponentTick(StaticClass()))
        {
            ComponentTickRegistration tick;
            tick.Name = "GhostPose.Animation";
            tick.Run = [](Component& component, float deltaTime)
            { static_cast<GhostPoseComponent&>(component).TickGhosts(deltaTime); };
            tick.TimeChannel = Engine::TimeChannel::Animation;
            tick.Reads.push_back(Ecs::EcsColumnInfoOf<Ecs::EcsWorldTransform>().Type);
            tick.Writes.push_back(Ecs::EcsColumnInfoOf<Ecs::EcsSkinnedRender>().Type);
            tick.Writes.push_back(Ecs::EcsColumnInfoOf<Ecs::EcsLocalTransform>().Type);
            world->RegisterComponentTick(StaticClass(), tick);
        }
        SetTickEnabled(true);
    }

    void GhostPoseComponent::EndPlay()
    {
        SetTickEnabled(false);
        DestroyGhosts();
        Component::EndPlay();
    }

    void GhostPoseComponent::OnEcsRowAttached()
    {
        Component::OnEcsRowAttached();
        // 部分木を付け直すと World が Entity ID を振り直す。確定後の Tick で引き直す。
        m_bRefreshGhostEntityIds = true;
    }

    void GhostPoseComponent::OnEcsRowDetaching()
    {
        // 部分木を外すと子の行が Component の行より先に外れる。子の行が残るときだけ回収する。
        for (uint32_t index = 0; index < kMaxGhostPoseStages; ++index)
        {
            const Entity* child = FindGhostEntity(index);
            if (child && !child->GetEcsEntity().IsNull())
            {
                DestroyGhosts();
                break;
            }
        }
        Component::OnEcsRowDetaching();
    }

    void GhostPoseComponent::Enable()
    {
        Component::Enable();
    }

    void GhostPoseComponent::Disable()
    {
        Component::Disable();
        DestroyGhosts();
    }

    void GhostPoseComponent::OnPropertyApplied(const ClassProperty& property)
    {
        Component::OnPropertyApplied(property);
        if (&property == s_PropertyPtr_Mode && m_AppliedMode != GetMode())
        {
            m_AppliedMode = GetMode();
            ClearHistory();
        }
        if (&property == s_PropertyPtr_ClipName)
        {
            m_bWarnedMissingClip = false;
        }
    }

    void GhostPoseComponent::SetMode(GhostPoseMode mode)
    {
        Mode = mode;
        OnPropertyApplied(*s_PropertyPtr_Mode);
    }

    void GhostPoseComponent::SetClipTimeRange(float startSeconds, float endSeconds)
    {
        ClipStartSeconds = startSeconds;
        ClipEndSeconds = endSeconds;
    }

    void GhostPoseComponent::SetScheduledPoses(Container::Span<const Animation::GhostPoseSet> poses)
    {
        const size_t count = std::min<size_t>(poses.size(), kMaxGhostPoseStages);
        // 現在の予告の部分範囲も指定できるように、コピーしてから末尾を捨てる。
        if (count > m_ScheduledPoses.size())
        {
            m_ScheduledPoses.resize(count);
        }
        for (size_t index = 0; index < count; ++index)
        {
            m_ScheduledPoses[index] = poses[index];
        }
        m_ScheduledPoses.resize(count);
        m_PoseContexts.clear();
    }

    void GhostPoseComponent::ClearScheduledPoses()
    {
        SetScheduledPoses({});
    }

    void GhostPoseComponent::ClearHistory()
    {
        m_NextHistoryIndex = 0;
        m_HistoryCount = 0;
        m_HistoryElapsedSeconds = 0.0f;
    }

    Entity* GhostPoseComponent::FindGhostEntity(uint32_t index) const
    {
        const Entity* owner = GetOwner();
        if (!owner || owner->IsPendingDestroy() || index >= kMaxGhostPoseStages)
        {
            return nullptr;
        }
        const auto& ids = m_GhostChildIds[index];
        if (ids.EntityId == 0)
        {
            return nullptr;
        }

        // 所有する子を ID で引き、Tick ごとの World 全体の探索と一時配列を避ける。
        for (auto* inner : owner->GetInners())
        {
            auto* child = CastTo<Entity>(inner);
            if (!child || child->IsPendingDestroy())
            {
                continue;
            }
            if (m_bRefreshGhostEntityIds)
            {
                const auto* mesh = child->GetComponent<SkinnedMeshComponent>();
                if (mesh && mesh->GetComponentId() == ids.MeshComponentId)
                {
                    return child;
                }
            }
            else if (child->GetObjectId() == ids.EntityId)
            {
                return child;
            }
        }
        return nullptr;
    }

    uint32_t GhostPoseComponent::GetActiveGhostCount() const
    {
        uint32_t count = 0;
        for (uint32_t index = 0; index < kMaxGhostPoseStages; ++index)
        {
            if (FindGhostEntity(index))
            {
                ++count;
            }
        }
        return count;
    }

    uint64_t GhostPoseComponent::GetGhostEntityId(uint32_t index) const
    {
        const Entity* child = FindGhostEntity(index);
        return child ? child->GetObjectId() : 0;
    }

    SkinnedMeshComponent* GhostPoseComponent::FindGhostMesh(uint32_t index) const
    {
        const Entity* child = FindGhostEntity(index);
        auto* mesh = child ? child->GetComponent<SkinnedMeshComponent>() : nullptr;
        return mesh && !mesh->IsPendingDestroy() ? mesh : nullptr;
    }

    void GhostPoseComponent::RemoveGhost(World* world, uint32_t index)
    {
        auto& ids = m_GhostChildIds[index];
        const uint64_t id = world && m_bRefreshGhostEntityIds ? GetGhostEntityId(index) : ids.EntityId;
        ids = {};
        if (world && id != 0)
        {
            if (Entity* child = world->FindEntityByObjectId(id); child && !child->IsPendingDestroy())
            {
                world->RemoveEntity(child);
            }
        }
    }

    void GhostPoseComponent::DestroyGhosts()
    {
        ClearHistory();
        World* world = GetGhostRemovalWorld(GetOwner());
        for (uint32_t index = kMaxGhostPoseStages; index > 0; --index)
        {
            RemoveGhost(world, index - 1);
        }
        m_LodPlan = GhostLodPlan{};
        m_bUsedWorldTransforms = false;
    }

    SkinnedMeshComponent* GhostPoseComponent::CreateGhost(World& world, const SkinnedMeshComponent& source,
                                                         Rendering::MaterialHandle material, uint32_t index)
    {
        Entity* child = world.SpawnEntity<Entity>(GetOwner());
        if (!child)
        {
            return nullptr;
        }

        child->SetFlag(OF_Transient, true);
        ResetLocalTransform(*child);
        auto* ghost = world.CreateComponent<SkinnedMeshComponent>(child);
        if (ghost)
        {
            ghost->SetSkeletalAsset(m_SkeletalAsset);
            ghost->SetExternalAnimationDriven(true);
            ghost->SetCastShadow(false);
            ghost->SetVisible(false);
            if (CopyGhostMaterials(source, material, *ghost))
            {
                m_GhostChildIds[index] = {child->GetObjectId(), ghost->GetComponentId()};
                return ghost;
            }
        }
        world.RemoveEntity(child);
        return nullptr;
    }

    GhostLodPlan GhostPoseComponent::PlanGhostLods(uint64_t ownerTriangles, Container::Span<const uint32_t> lodTriangles,
                                                  uint64_t fallbackTriangles, uint32_t requestedStages, uint64_t budget)
    {
        GhostLodPlan plan;
        plan.StageCount = std::min(requestedStages, kMaxGhostPoseStages);
        plan.TotalTriangles = ownerTriangles;
        uint64_t remaining = budget > ownerTriangles ? budget - ownerTriangles : 0;

        if (lodTriangles.empty())
        {
            if (fallbackTriangles != 0)
            {
                plan.StageCount = static_cast<uint32_t>(std::min<uint64_t>(plan.StageCount, remaining / fallbackTriangles));
                plan.TotalTriangles += plan.StageCount * fallbackTriangles;
            }
            return plan;
        }

        const uint64_t coarsestTriangles = lodTriangles.back();
        if (coarsestTriangles != 0)
        {
            plan.StageCount = static_cast<uint32_t>(std::min<uint64_t>(plan.StageCount, remaining / coarsestTriangles));
        }

        for (uint32_t stage = 0; stage < plan.StageCount; ++stage)
        {
            // 後続の各段の最粗 LOD を確保した上で、この段に収まる最細 LOD を選ぶ。
            const uint64_t available = remaining - (plan.StageCount - stage - 1) * coarsestTriangles;
            for (size_t lod = 0; lod < lodTriangles.size(); ++lod)
            {
                const uint32_t triangles = lodTriangles[lod];
                if (triangles <= available)
                {
                    plan.MinLods[stage] = static_cast<uint32_t>(lod);
                    plan.TotalTriangles += triangles;
                    remaining -= triangles;
                    break;
                }
            }
        }
        return plan;
    }

    bool GhostPoseComponent::SamplePose(const Container::TSharedPtr<AnimationClipResource>& clip, float timeSeconds,
                                        const SkeletonResource& skeleton, const SkinnedMeshResource& mesh,
                                        const Math::Matrix4x4& meshTransform)
    {
        if (!clip)
        {
            return false;
        }

        auto entry = std::find_if(m_PoseContexts.begin(), m_PoseContexts.end(), [&clip](const CachedPoseContext& cached)
        {
            return cached.Clip == clip;
        });
        if (entry == m_PoseContexts.end())
        {
            if (m_PoseContexts.size() == kMaxGhostPoseStages)
            {
                m_PoseContexts.clear();
            }
            m_PoseContexts.emplace_back();
            entry = m_PoseContexts.end() - 1;
            entry->Clip = clip;
        }

        auto& context = entry->Context;
        using Builder = Animation::SkeletalPoseBuilder;
        if (!Builder::IsPreparedFor(context, skeleton, *clip, mesh, meshTransform) &&
            !Builder::Prepare(skeleton, *clip, mesh, meshTransform, context))
        {
            return false;
        }
        return Builder::SampleClipToLocalPose(context, *clip, timeSeconds, m_LocalPose);
    }

    void GhostPoseComponent::RecordHistory(float deltaTime, const Entity& owner, const SkinnedMeshComponent& source,
                                           const SkeletonResource& skeleton, const SkinnedMeshResource& mesh,
                                           const Math::Matrix4x4& meshTransform)
    {
        const float interval = std::fmax(HistoryIntervalSeconds.Get(), 1.0f / 240.0f);
        m_HistoryElapsedSeconds += deltaTime;
        if (m_HistoryCount != 0 && m_HistoryElapsedSeconds < interval)
        {
            return;
        }

        const Animation::LocalPose* pose = nullptr;
        if (const auto* animator = owner.GetComponent<AnimatorComponent>(); animator && !animator->IsPendingDestroy())
        {
            // Animation 群では前のフレームに確定した姿勢を読める。
            const auto& finalPose = animator->GetFinalPose();
            if (!finalPose.empty() && finalPose.size() == skeleton.GetPoseRuntime().Parents.size())
            {
                pose = &finalPose;
            }
        }
        if (!pose && SamplePose(source.GetAnimationClip(), source.GetAnimationTimeSeconds(), skeleton, mesh, meshTransform))
        {
            pose = &m_LocalPose;
        }
        if (!pose)
        {
            if (!m_bWarnedHistoryPoseFailure)
            {
                LOG_WARNING("GHOST_POSE_HISTORY_FAILED 持ち主の姿勢を履歴に記録できません");
                m_bWarnedHistoryPoseFailure = true;
            }
            return;
        }

        auto& sample = m_History[m_NextHistoryIndex];
        sample.Pose = *pose;
        sample.WorldTransform = owner.GetWorldTransform();
        m_NextHistoryIndex = (m_NextHistoryIndex + 1) % kMaxGhostPoseStages;
        m_HistoryCount = std::min(m_HistoryCount + 1, kMaxGhostPoseStages);

        m_HistoryElapsedSeconds = std::fmax(0.0f, m_HistoryElapsedSeconds - interval);
        if (m_HistoryElapsedSeconds >= interval)
        {
            // 長い Tick の後に、残り時間で同じ姿勢を繰り返し記録しない。
            m_HistoryElapsedSeconds = 0.0f;
        }
    }

    void GhostPoseComponent::TickGhosts(float deltaTime)
    {
        Entity* owner = GetOwner();
        World* world = GetGhostRemovalWorld(owner);
        auto* source = world ? owner->GetComponent<SkinnedMeshComponent>() : nullptr;
        // 子を回収できるよう、生成はこの Component の ECS 行が付いてから行う。
        if (!IsActive() || GetEcsEntity().IsNull() || !source || source->IsPendingDestroy())
        {
            DestroyGhosts();
            return;
        }

        if (m_bRefreshGhostEntityIds)
        {
            for (uint32_t index = 0; index < kMaxGhostPoseStages; ++index)
            {
                m_GhostChildIds[index].EntityId = GetGhostEntityId(index);
            }
            m_bRefreshGhostEntityIds = false;
        }

        const auto asset = source->GetSkeletalAsset();
        if (asset != m_SkeletalAsset)
        {
            DestroyGhosts();
            m_PoseContexts.clear();
            m_SkeletalAsset = asset;
            m_bWarnedMissingClip = false;
            m_bWarnedPoseFailure = false;
        }
        if (!asset || !asset->GetMesh() || !asset->GetSkeleton() || !asset->GetMesh()->IsLoaded() ||
            !asset->GetMesh()->GetRenderAssetLease())
        {
            DestroyGhosts();
            return;
        }
        const auto& mesh = *asset->GetMesh();
        const auto& skeleton = *asset->GetSkeleton();
        const auto& lease = *mesh.GetRenderAssetLease();
        const auto meshTransform = LoadMeshNodeGlobalTransform(mesh.GetMeshNodeGlobalTransform());

        const GhostPoseMode mode = GetMode();
        const uint32_t stageCount = GetStageCount();
        if (stageCount != m_PreviousStageCount)
        {
            ClearHistory();
            m_PreviousStageCount = stageCount;
        }
        if (mode == GhostPoseMode::History)
        {
            RecordHistory(deltaTime, *owner, *source, skeleton, mesh, meshTransform);
        }

        uint32_t requestedStages = 0;
        if (mode == GhostPoseMode::Scheduled)
        {
            requestedStages = static_cast<uint32_t>(m_ScheduledPoses.size());
        }
        else if (mode == GhostPoseMode::ClipTimes || mode == GhostPoseMode::History)
        {
            requestedStages = stageCount;
        }

        if (lease.HasLodTables())
        {
            const auto& lods = lease.GetLodTables().Lods;
            Container::FixedArray<uint32_t, Skeletal::MaximumSkinLodCount> triangles;
            const size_t lodCount = std::min(lods.size(), triangles.size());
            for (size_t lod = 0; lod < lodCount; ++lod)
            {
                triangles[lod] = lods[lod].TriangleCount;
            }
            const uint64_t ownerTriangles = lodCount == 0 ? 0 : triangles[std::min<size_t>(source->GetMinLod(), lodCount - 1)];
            m_LodPlan = PlanGhostLods(ownerTriangles, {triangles.data(), lodCount}, 0, requestedStages, GetTriangleBudget());
        }
        else
        {
            const uint64_t triangles = lease.GetIndices().size() / 3;
            m_LodPlan = PlanGhostLods(triangles, {}, triangles, requestedStages, GetTriangleBudget());
        }

        for (uint32_t index = kMaxGhostPoseStages; index > m_LodPlan.StageCount; --index)
        {
            RemoveGhost(world, index - 1);
        }
        if (m_LodPlan.StageCount == 0)
        {
            m_bUsedWorldTransforms = false;
            return;
        }

        const auto material = source->GetMaterial();
        const bool bRefreshMaterials = material != m_SourceMaterial || lease.GetHandle() != m_MaterialMesh;
        Container::FixedArray<SkinnedMeshComponent*, kMaxGhostPoseStages> ghosts;
        for (uint32_t index = 0; index < m_LodPlan.StageCount; ++index)
        {
            auto* ghost = FindGhostMesh(index);
            if (!ghost)
            {
                RemoveGhost(world, index);
                ghost = CreateGhost(*world, *source, material, index);
            }
            else if (bRefreshMaterials && !CopyGhostMaterials(*source, material, *ghost))
            {
                RemoveGhost(world, index);
                ghost = nullptr;
            }
            if (!ghost)
            {
                if (!m_bWarnedCreateFailure)
                {
                    LOG_WARNING("GHOST_POSE_SETUP_FAILED 残像の子 Entity または材質を設定できません");
                    m_bWarnedCreateFailure = true;
                }
                return;
            }
            ghosts[index] = ghost;
        }
        m_bWarnedCreateFailure = false;
        m_SourceMaterial = material;
        m_MaterialMesh = lease.GetHandle();

        const auto ownerClip = source->GetAnimationClip();
        auto clip = ownerClip;
        float start = 0.0f;
        float end = 0.0f;
        if (mode == GhostPoseMode::ClipTimes)
        {
            if (!ClipName.Get().empty())
            {
                if (auto namedClip = asset->GetClip(Container::StringView(ClipName.Get())))
                {
                    clip = namedClip;
                    m_bWarnedMissingClip = false;
                }
                else if (!m_bWarnedMissingClip)
                {
                    LOG_WARNING("GHOST_POSE_CLIP_NOT_FOUND 指定されたクリップが見つからないため、持ち主のクリップを使います");
                    m_bWarnedMissingClip = true;
                }
            }
            if (clip)
            {
                const float duration = std::max(0.0f, clip->GetClip().DurationSeconds);
                start = std::clamp(ClipStartSeconds.Get(), 0.0f, duration);
                end = ClipEndSeconds.Get() < 0.0f ? duration : std::clamp(ClipEndSeconds.Get(), 0.0f, duration);
            }
        }

        const float timeExponent = std::fmax(TimeDistributionExponent.Get(), 1e-3f);
        const float opacityExponent = std::fmax(OpacityCurveExponent.Get(), 1e-3f);
        for (uint32_t index = 0; index < m_LodPlan.StageCount; ++index)
        {
            auto& ghost = *ghosts[index];
            ghost.SetMinLod(m_LodPlan.MinLods[index]);
            float timeSeconds = 0.0f;
            float opacity;
            const Animation::LocalPose* pose = &m_LocalPose;
            if (mode == GhostPoseMode::Scheduled)
            {
                const auto& scheduled = m_ScheduledPoses[index];
                clip = scheduled.Clip ? scheduled.Clip : ownerClip;
                timeSeconds = scheduled.TimeSeconds;
                opacity = scheduled.Opacity;
                ghost.GetOwner()->SetWorldTransform(scheduled.WorldTransform);
            }
            else
            {
                const float t = m_LodPlan.StageCount == 1 ? 0.0f :
                    static_cast<float>(index) / static_cast<float>(m_LodPlan.StageCount - 1);
                opacity = std::lerp(OpacityNear.Get(), OpacityFar.Get(), std::pow(t, opacityExponent));
                if (mode == GhostPoseMode::History)
                {
                    if (index >= m_HistoryCount)
                    {
                        ghost.SetVisible(false);
                        continue;
                    }
                    const uint32_t historyIndex = (m_NextHistoryIndex + kMaxGhostPoseStages - 1 - index) % kMaxGhostPoseStages;
                    const auto& sample = m_History[historyIndex];
                    pose = &sample.Pose;
                    ghost.GetOwner()->SetWorldTransform(sample.WorldTransform);
                }
                else
                {
                    timeSeconds = std::lerp(start, end, std::pow(t, timeExponent));
                    if (m_bUsedWorldTransforms)
                    {
                        ResetLocalTransform(*ghost.GetOwner());
                    }
                }
            }

            opacity = std::fmin(1.0f, std::fmax(0.0f, opacity));
            const bool bPoseReady = (mode == GhostPoseMode::History ||
                                     SamplePose(clip, timeSeconds, skeleton, mesh, meshTransform)) &&
                                    ghost.SubmitLocalPose(*pose);
            const bool bVisible = bPoseReady && opacity > 0.0f;
            ghost.SetVisible(bVisible);
            if (bVisible)
            {
                ghost.SetOpacity(opacity);
            }
            if (!bPoseReady && !m_bWarnedPoseFailure)
            {
                if (mode == GhostPoseMode::History)
                {
                    LOG_WARNING("GHOST_POSE_SAMPLE_FAILED 履歴を使って残像の姿勢を設定できません");
                }
                else
                {
                    LOG_WARNING("GHOST_POSE_SAMPLE_FAILED クリップを使って残像の姿勢を設定できません");
                }
                m_bWarnedPoseFailure = true;
            }
        }
        m_bUsedWorldTransforms = mode == GhostPoseMode::Scheduled || mode == GhostPoseMode::History;
    }
} // namespace NorvesLib::Core::Component

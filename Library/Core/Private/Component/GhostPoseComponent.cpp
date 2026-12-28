// GhostPoseComponent の子 Entity の管理と、残像の姿勢・LOD の更新を実装する。
// Animation 群で子の姿勢と表示を更新し、PostPhysics 群で Scheduled と History の段を目標のワールド変換に置き直す。
// History は PoseFinalize 群で姿勢と変換を履歴に積み、PostPhysics 群で物理後の持ち主の変換に書き換える。
// 再利用する子はシーンに保存せず、持ち主の終了・無効化や本体スキンの変更に応じて回収する。
#include "Component/GhostPoseComponent.h"

#include "Animation/SkeletalAssetResource.h"
#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Rendering/SkinnedLodSelection.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Component
{
    namespace
    {
        constexpr auto kGhostTickGroups = TickGroupBit(ETickGroup::Animation) | TickGroupBit(ETickGroup::PoseFinalize) |
                                          TickGroupBit(ETickGroup::PostPhysics);

        // 通し番号は実行時の回収だけに使う。保存・Prefab・複製・ECS では通常の Entity として扱えるよう、
        // リフレクションを登録せず Entity::GetClass() を継承する。
        class GhostPoseChildEntity final : public Entity
        {
        public:
            GhostPoseChildEntity()
                : m_Serial(s_NextSerial++)
            {
                if (s_NextSerial == 0)
                {
                    ++s_NextSerial;
                }
            }

            GhostPoseChildEntity(const GhostPoseChildEntity&) = delete;
            GhostPoseChildEntity& operator=(const GhostPoseChildEntity&) = delete;

            uint64_t GetSerial() const { return m_Serial; }

        private:
            static inline uint64_t s_NextSerial = 1;
            const uint64_t m_Serial;
        };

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

        void DestroyDetachedGhost(Entity& owner, Entity& child)
        {
            if (!owner.RemoveInner(&child))
            {
                return;
            }

            if (child.HasFlag(OF_HeapOwned))
            {
                child.SetFlag(OF_PendingDestroy, true);
                return;
            }

            child.Finalize();
            delete &child;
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
        SetTickGroupMask(kGhostTickGroups);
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
            tick.Name = "GhostPose.AnimationPoseFinalizePostPhysics";
            tick.bPrimaryGroupOnly = false;
            tick.Groups = kGhostTickGroups;
            tick.GroupRuns[static_cast<size_t>(ETickGroup::Animation)] = [](Component& component, float deltaTime)
            { static_cast<GhostPoseComponent&>(component).TickGhosts(deltaTime); };
            tick.GroupRuns[static_cast<size_t>(ETickGroup::PoseFinalize)] = [](Component& component, float)
            { static_cast<GhostPoseComponent&>(component).CaptureHistory(); };
            tick.GroupRuns[static_cast<size_t>(ETickGroup::PostPhysics)] = [](Component& component, float)
            { static_cast<GhostPoseComponent&>(component).PlaceGhostsAfterMovement(); };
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

    void GhostPoseComponent::OnRemovingFromOwnerOutsideWorld()
    {
        DestroyGhosts();
    }

    void GhostPoseComponent::OnDisabled()
    {
        Component::OnDisabled();
        DestroyGhosts();
    }

    void GhostPoseComponent::OnOwnerDeactivated()
    {
        Component::OnOwnerDeactivated();
        // 後順の通知なので残像の子の走査は済んでいる。
        // 祖先が走査中の写しが参照するのは持ち主までなので、World の外で残像の子を外しても走査を続けられる。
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
        m_CapturedHistoryIndex = kMaxGhostPoseStages;
        m_HistoryCount = 0;
        m_HistoryElapsedSeconds = 0.0f;
        m_bCaptureHistory = false;
    }

    // 持ち主の直下で番地が一致した子を調べ、生成時の通し番号で同じ Entity か確かめる。
    Entity* GhostPoseComponent::FindGhostEntity(uint32_t index) const
    {
        const Entity* owner = GetOwner();
        if (!owner || owner->IsPendingDestroy() || index >= kMaxGhostPoseStages)
        {
            return nullptr;
        }
        const auto& stage = m_GhostStages[index];
        if (!stage.Child)
        {
            return nullptr;
        }

        for (auto* inner : owner->GetInners())
        {
            if (inner != stage.Child)
            {
                continue;
            }
            auto* child = dynamic_cast<GhostPoseChildEntity*>(inner);
            if (child && child->GetSerial() == stage.ChildSerial && !child->IsPendingDestroy())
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
        if (!child)
        {
            return nullptr;
        }

        const uint64_t meshComponentId = m_GhostStages[index].MeshComponentId;
        for (auto* inner : child->GetInners())
        {
            auto* mesh = CastTo<SkinnedMeshComponent>(inner);
            if (mesh && mesh->GetComponentId() == meshComponentId && !mesh->IsPendingDestroy())
            {
                return mesh;
            }
        }
        return nullptr;
    }

    void GhostPoseComponent::RemoveGhost(World* world, uint32_t index, Entity* detachedOwner)
    {
        Entity* child = FindGhostEntity(index);
        m_GhostStages[index] = {};
        if (child && world && child->GetWorld() == world && !child->IsPendingDestroy())
        {
            world->RemoveEntity(child);
        }
        else if (child && detachedOwner)
        {
            DestroyDetachedGhost(*detachedOwner, *child);
        }
    }

    void GhostPoseComponent::DestroyGhosts()
    {
        ClearHistory();
        m_PlacementTickSerial = 0;
        Entity* owner = GetOwner();
        World* world = GetGhostRemovalWorld(owner);
        Entity* detachedOwner = owner && !owner->IsPendingDestroy() && owner->GetWorld() == nullptr ? owner : nullptr;
        for (uint32_t index = kMaxGhostPoseStages; index > 0; --index)
        {
            RemoveGhost(world, index - 1, detachedOwner);
        }
        m_LodPlan = GhostLodPlan{};
        m_VisibleGhostCount = 0;
        m_VisibleTriangleCount = 0;
        m_SourceMaterials.clear();
        m_MaterialMesh = {};
        m_bUsedWorldTransforms = false;
    }

    SkinnedMeshComponent* GhostPoseComponent::CreateGhost(World& world, const SkinnedMeshComponent& source,
                                                         Rendering::MaterialHandle material, uint32_t index)
    {
        auto* child = world.SpawnEntity<GhostPoseChildEntity>(GetOwner());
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
                m_GhostStages[index] = {child, child->GetSerial(), ghost->GetComponentId()};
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
        plan.OwnerTriangles = ownerTriangles;
        plan.TotalTriangles = ownerTriangles;
        uint64_t remaining = budget > ownerTriangles ? budget - ownerTriangles : 0;

        if (lodTriangles.empty())
        {
            if (fallbackTriangles != 0)
            {
                plan.StageCount = static_cast<uint32_t>(std::min<uint64_t>(plan.StageCount, remaining / fallbackTriangles));
                plan.TotalTriangles += plan.StageCount * fallbackTriangles;
            }
            for (uint32_t stage = 0; stage < plan.StageCount; ++stage)
            {
                plan.StageTriangles[stage] = fallbackTriangles;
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
                    plan.StageTriangles[stage] = triangles;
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

    void GhostPoseComponent::CaptureHistory()
    {
        if (!m_bCaptureHistory)
        {
            return;
        }
        m_bCaptureHistory = false;

        Entity* owner = GetOwner();
        const World* world = GetGhostRemovalWorld(owner);
        if (!world || world->GetTickSerial() != m_HistoryTickSerial || GetMode() != GhostPoseMode::History ||
            !IsActive() || IsPendingDestroy() || GetEcsEntity().IsNull() || !owner->IsActiveInHierarchy())
        {
            return;
        }

        const float interval = std::fmax(HistoryIntervalSeconds.Get(), 1.0f / 240.0f);
        if (m_HistoryCount != 0 && m_HistoryElapsedSeconds < interval)
        {
            return;
        }

        const auto* source = owner->GetComponent<SkinnedMeshComponent>();
        const auto& asset = m_SkeletalAsset;
        if (!source || source->IsPendingDestroy() || !source->IsActive() || !source->IsVisible() ||
            !asset || source->GetSkeletalAsset() != asset || !asset->GetMesh() || !asset->GetSkeleton() ||
            !asset->GetMesh()->IsLoaded() || !asset->GetMesh()->GetRenderAssetLease())
        {
            return;
        }
        const auto& skeleton = *asset->GetSkeleton();

        const Animation::LocalPose* pose = nullptr;
        if (const auto* animator = owner->GetComponent<AnimatorComponent>(); animator && !animator->IsPendingDestroy())
        {
            const auto& finalPose = animator->GetFinalPose();
            if (!finalPose.empty() && finalPose.size() == skeleton.GetPoseRuntime().Parents.size())
            {
                pose = &finalPose;
            }
        }
        else if (SamplePose(source->GetAnimationClip(), source->GetAnimationTimeSeconds(), skeleton,
                             *asset->GetMesh(), source->GetMeshNodeGlobalTransform()))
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
        sample.WorldTransform = owner->GetWorldTransform();
        m_CapturedHistoryIndex = m_NextHistoryIndex;
        m_CapturedHistoryTickSerial = world->GetTickSerial();
        m_NextHistoryIndex = (m_NextHistoryIndex + 1) % kMaxGhostPoseStages;
        m_HistoryCount = std::min(m_HistoryCount + 1, kMaxGhostPoseStages);

        m_HistoryElapsedSeconds = std::fmax(0.0f, m_HistoryElapsedSeconds - interval);
        if (m_HistoryElapsedSeconds >= interval)
        {
            // 長い Tick の後に、残り時間で同じ姿勢を繰り返し記録しない。
            m_HistoryElapsedSeconds = 0.0f;
        }
    }

    void GhostPoseComponent::PlaceGhostsAfterMovement()
    {
        Entity* owner = GetOwner();
        const World* world = GetGhostRemovalWorld(owner);
        if (!world || world->GetTickSerial() != m_PlacementTickSerial ||
            !IsActive() || IsPendingDestroy() || GetEcsEntity().IsNull() || !owner->IsActiveInHierarchy())
        {
            return;
        }

        for (uint32_t index = 0; index < kMaxGhostPoseStages; ++index)
        {
            const auto& placement = m_GhostPlacements[index];
            if (!placement.bHasTarget)
            {
                continue;
            }
            if (Entity* child = FindGhostEntity(index))
            {
                child->SetWorldTransform(placement.WorldTransform);
            }
        }

        if (m_CapturedHistoryIndex < kMaxGhostPoseStages && world->GetTickSerial() == m_CapturedHistoryTickSerial)
        {
            m_History[m_CapturedHistoryIndex].WorldTransform = owner->EvaluateWorldTransform();
            m_CapturedHistoryIndex = kMaxGhostPoseStages;
        }
    }

    void GhostPoseComponent::TickGhosts(float deltaTime)
    {
        m_PlacementTickSerial = 0;
        m_GhostPlacements.fill({});
        m_bCaptureHistory = false;
        m_VisibleGhostCount = 0;
        m_VisibleTriangleCount = 0;

        Entity* owner = GetOwner();
        World* world = GetGhostRemovalWorld(owner);
        const uint64_t tickSerial = world ? world->GetTickSerial() : 0;
        if (world && m_bPreviousTickSerialValid && tickSerial != m_PreviousTickSerial &&
            tickSerial != m_PreviousTickSerial + 1)
        {
            // 無効な部分木には Tick が届かないため、再開時に以前の残像と履歴を回収する。
            DestroyGhosts();
        }
        m_PreviousTickSerial = tickSerial;
        m_bPreviousTickSerialValid = world != nullptr;

        auto* source = world ? owner->GetComponent<SkinnedMeshComponent>() : nullptr;
        // この Component の ECS 行が付いてから残像を生成する。
        if (!IsActive() || GetEcsEntity().IsNull() || !source || source->IsPendingDestroy() ||
            !source->IsActive() || !source->IsVisible())
        {
            DestroyGhosts();
            return;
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
        const auto meshTransform = source->GetMeshNodeGlobalTransform();

        const GhostPoseMode mode = GetMode();
        const uint32_t stageCount = GetStageCount();
        if (stageCount != m_PreviousStageCount)
        {
            ClearHistory();
            m_PreviousStageCount = stageCount;
        }
        if (mode == GhostPoseMode::History)
        {
            m_HistoryElapsedSeconds += deltaTime;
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
            const auto lodCount = static_cast<uint32_t>(std::min(lods.size(), triangles.size()));
            for (uint32_t lod = 0; lod < lodCount; ++lod)
            {
                triangles[lod] = lods[lod].TriangleCount;
            }
            const uint32_t ownerLod = Rendering::ApplySkinnedLodLimits(0, lodCount, source->GetMinLod(), source->GetForcedLod());
            const uint64_t ownerTriangles = lodCount == 0 ? 0 : triangles[ownerLod];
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
        const auto meshHandle = lease.GetHandle();
        const uint32_t slotCount = source->GetMaterialSlotCount();
        bool bRefreshMaterials = meshHandle != m_MaterialMesh || slotCount != m_SourceMaterials.size();
        for (uint32_t slot = 0; !bRefreshMaterials && slot < slotCount; ++slot)
        {
            Rendering::MaterialHandle slotMaterial;
            bRefreshMaterials = !source->TryGetSlotMaterial(slot, slotMaterial) || slotMaterial != m_SourceMaterials[slot];
        }
        for (uint32_t index = 0; !bRefreshMaterials && index < Rendering::ShadingParamCount; ++index)
        {
            bRefreshMaterials = source->GetShadingParams(index) != m_SourceShadingParams[index];
        }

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
                // 一部の段だけ写し直した場合にも、次の Tick では全段を更新する。
                m_MaterialMesh = {};
                if (!m_bWarnedCreateFailure)
                {
                    LOG_WARNING("GHOST_POSE_SETUP_FAILED 残像の子 Entity または材質を設定できません");
                    m_bWarnedCreateFailure = true;
                }
                return;
            }
            ghost->SetFurWetness(source->GetFurWetness());
            ghosts[index] = ghost;
        }
        m_bWarnedCreateFailure = false;
        if (bRefreshMaterials)
        {
            m_SourceMaterials.resize(slotCount);
            for (uint32_t slot = 0; slot < slotCount; ++slot)
            {
                m_SourceMaterials[slot] = source->GetMaterial(slot);
            }
            for (uint32_t index = 0; index < Rendering::ShadingParamCount; ++index)
            {
                m_SourceShadingParams[index] = source->GetShadingParams(index);
            }
            m_MaterialMesh = meshHandle;
        }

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
        m_VisibleTriangleCount = m_LodPlan.OwnerTriangles;
        for (uint32_t index = 0; index < m_LodPlan.StageCount; ++index)
        {
            auto& ghost = *ghosts[index];
            Entity& child = *ghost.GetOwner();
            child.SetInheritParentRenderInterpolation(mode == GhostPoseMode::ClipTimes);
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
                child.SetWorldTransform(scheduled.WorldTransform);
                m_GhostPlacements[index] = {scheduled.WorldTransform, true};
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
                    child.SetWorldTransform(sample.WorldTransform);
                    m_GhostPlacements[index] = {sample.WorldTransform, true};
                }
                else
                {
                    timeSeconds = std::lerp(start, end, std::pow(t, timeExponent));
                    if (m_bUsedWorldTransforms)
                    {
                        ResetLocalTransform(child);
                    }
                }
            }

            if (!Math::MatrixUtils::ApproxEqual(ghost.GetMeshNodeGlobalTransform(), meshTransform))
            {
                ghost.SetMeshNodeGlobalTransform(meshTransform);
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
                ++m_VisibleGhostCount;
                m_VisibleTriangleCount += m_LodPlan.StageTriangles[index];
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
        m_PlacementTickSerial = tickSerial;
        m_bUsedWorldTransforms = mode == GhostPoseMode::Scheduled || mode == GhostPoseMode::History;
        if (mode == GhostPoseMode::History)
        {
            m_HistoryTickSerial = tickSerial;
            m_bCaptureHistory = true;
        }
    }
} // namespace NorvesLib::Core::Component

// スキンの姿勢を標本化し、三角形の予算内で残像を表示する。
#pragma once

#include "Animation/GhostPoseSet.h"
#include "Animation/SkeletalPoseBuilder.h"
#include "Component.h"
#include "Container/FixedArray.h"
#include "Container/Span.h"
#include "Math/Transform.h"
#include "Rendering/SkinnedMeshTypes.h"

#include <cstdint>

namespace NorvesLib::Core
{
    class SkeletalAssetResource;
    class World;
}

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;

    enum class GhostPoseMode : uint8_t
    {
        ClipTimes,
        Scheduled,
        History
    };

    inline constexpr uint32_t kMaxGhostPoseStages = 16;

    struct GhostLodPlan
    {
        uint32_t StageCount = 0;
        Container::FixedArray<uint32_t, kMaxGhostPoseStages> MinLods =
            Container::FixedArray<uint32_t, kMaxGhostPoseStages>(0);
        uint64_t TotalTriangles = 0;
        uint64_t OwnerTriangles = 0;
        Container::FixedArray<uint64_t, kMaxGhostPoseStages> StageTriangles =
            Container::FixedArray<uint64_t, kMaxGhostPoseStages>(0);
    };

    class GhostPoseComponent : public Component
    {
        REFLECTION_CLASS(GhostPoseComponent, Component)

    public:
        GhostPoseComponent();
        explicit GhostPoseComponent(const FieldInitializer* initializer);
        explicit GhostPoseComponent(const IUnknown* sourceObject);
        ~GhostPoseComponent() override;

        void Initialize() override;
        void Finalize() override;
        void BeginPlay() override;
        void EndPlay() override;
        void Enable() override;
        void Disable() override;
        void OnOwnerDeactivated() override;
        void OnPropertyApplied(const ClassProperty& property) override;

        void TickGhosts(float deltaTime);

        void SetMode(GhostPoseMode mode);
        GhostPoseMode GetMode() const { return Mode.Get(); }
        void SetStageCount(uint32_t count) { StageCount = count; }
        uint32_t GetStageCount() const { return StageCount.Get(); }
        void SetTriangleBudget(uint32_t budget) { TriangleBudget = budget; }
        uint32_t GetTriangleBudget() const { return TriangleBudget.Get(); }
        void SetClipTimeRange(float startSeconds, float endSeconds);

        void SetScheduledPoses(Container::Span<const Animation::GhostPoseSet> poses);
        void ClearScheduledPoses();
        const Container::VariableArray<Animation::GhostPoseSet>& GetScheduledPoses() const { return m_ScheduledPoses; }
        void ClearHistory();

        /// 残像の子を破棄する。必要な段は次の Tick で作り直す。
        void DestroyGhosts();
        uint32_t GetActiveGhostCount() const;
        uint64_t GetPlannedTriangleCount() const { return m_LodPlan.TotalTriangles; }

        /// 予算内に収まる残像の段数を返す。
        uint32_t GetPlannedGhostCount() const { return m_LodPlan.StageCount; }
        /// 直前の TickGhosts で姿勢を渡して表示した残像の段数を返す。
        uint32_t GetVisibleGhostCount() const { return m_VisibleGhostCount; }
        /// 直前の TickGhosts で表示した残像と本体の三角形数の見積もりを返す。
        uint64_t GetVisibleTriangleCount() const { return m_VisibleTriangleCount; }

        uint64_t GetGhostEntityId(uint32_t index) const;
        SkinnedMeshComponent* FindGhostMesh(uint32_t index) const;

        static GhostLodPlan PlanGhostLods(uint64_t ownerTriangles, Container::Span<const uint32_t> lodTriangles,
                                          uint64_t fallbackTriangles, uint32_t requestedStages, uint64_t budget);

    protected:
        void OnEcsRowAttached() override;
        void OnEcsRowDetaching() override;

        PROPERTY(GhostPoseMode, Mode)
        PROPERTY(uint32_t, StageCount)
        PROPERTY(Container::String, ClipName)
        PROPERTY(float, ClipStartSeconds)
        PROPERTY(float, ClipEndSeconds)
        PROPERTY(float, TimeDistributionExponent)
        PROPERTY(float, HistoryIntervalSeconds)
        PROPERTY(float, OpacityNear)
        PROPERTY(float, OpacityFar)
        PROPERTY(float, OpacityCurveExponent)
        PROPERTY(uint32_t, TriangleBudget)

    private:
        struct GhostChildIds
        {
            uint64_t EntityId = 0;
            uint64_t MeshComponentId = 0;
        };

        struct CachedPoseContext
        {
            Container::TSharedPtr<AnimationClipResource> Clip;
            Animation::SkeletalPoseContext Context;
        };

        struct HistorySample
        {
            Animation::LocalPose Pose;
            Math::Transform WorldTransform;
        };

        void SetDefaults();
        Entity* FindGhostEntity(uint32_t index) const;
        void RemoveGhost(World* world, uint32_t index);
        SkinnedMeshComponent* CreateGhost(World& world, const SkinnedMeshComponent& source,
                                           Rendering::MaterialHandle material, uint32_t index);
        bool SamplePose(const Container::TSharedPtr<AnimationClipResource>& clip, float timeSeconds,
                        const SkeletonResource& skeleton, const SkinnedMeshResource& mesh,
                        const Math::Matrix4x4& meshTransform);

        void CaptureHistory();

        Container::FixedArray<GhostChildIds, kMaxGhostPoseStages> m_GhostChildIds{};
        Container::TSharedPtr<SkeletalAssetResource> m_SkeletalAsset;
        Container::VariableArray<CachedPoseContext> m_PoseContexts;
        Animation::LocalPose m_LocalPose;
        Container::FixedArray<HistorySample, kMaxGhostPoseStages> m_History{};
        uint32_t m_NextHistoryIndex = 0;
        uint32_t m_HistoryCount = 0;
        uint32_t m_PreviousStageCount = 0;
        float m_HistoryElapsedSeconds = 0.0f;
        Container::VariableArray<Animation::GhostPoseSet> m_ScheduledPoses;
        GhostLodPlan m_LodPlan;
        uint32_t m_VisibleGhostCount = 0;
        uint64_t m_VisibleTriangleCount = 0;
        uint64_t m_PreviousTickSerial = 0;
        uint64_t m_HistoryTickSerial = 0;
        Container::VariableArray<Rendering::MaterialHandle> m_SourceMaterials;
        Container::FixedArray<float, Rendering::ShadingParamCount> m_SourceShadingParams =
            Container::FixedArray<float, Rendering::ShadingParamCount>(0.0f);
        Rendering::SkinnedMeshHandle m_MaterialMesh;
        GhostPoseMode m_AppliedMode = GhostPoseMode::ClipTimes;
        bool m_bPreviousTickSerialValid = false;
        bool m_bCaptureHistory = false;
        bool m_bRefreshGhostEntityIds = false;
        bool m_bUsedWorldTransforms = false;
        bool m_bWarnedHistoryPoseFailure = false;
        bool m_bWarnedCreateFailure = false;
        bool m_bWarnedMissingClip = false;
        bool m_bWarnedPoseFailure = false;
    };
} // namespace NorvesLib::Core::Component

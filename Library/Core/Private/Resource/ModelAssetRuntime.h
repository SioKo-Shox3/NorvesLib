#pragma once

#include "Resource/ModelAsyncLoadQueue.h"
#include "Resource/ModelHandleCache.h"

#include "Asset/AssetSystem.h"
#include "Container/PointerTypes.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"

namespace NorvesLib::Core::Rendering
{
    class MegaGeometryResources;
    class RenderResources;
    class TextureResources;
    struct AssetRuntimeSnapshotReloadTestAccess;
    struct ModelAssetRuntimeShutdownTestAccess;

    class ModelAssetRuntime final
    {
    public:
        ModelAssetRuntime() = default;
        ~ModelAssetRuntime();
        ModelAssetRuntime(const ModelAssetRuntime&) = delete;
        ModelAssetRuntime& operator=(const ModelAssetRuntime&) = delete;

        void Bind(TextureResources* pTextures,
                  MegaGeometryResources* pMegaGeometry);
        void Unbind();
        [[nodiscard]] bool IsBound() const;
        [[nodiscard]] bool SetAssetSystem(Container::TSharedPtr<const Asset::AssetSystem> assetSystem);
        [[nodiscard]] Container::TSharedPtr<const Asset::AssetSystem> GetAssetSystem() const;
        uint32_t LoadModelAsync(const Container::String& logicalPath,
                                ResourceIO::ModelAsyncLoadQueue::Callback callback);
        uint32_t FlushCompletedModelLoads(uint32_t maxLoadsPerFrame);
        void CancelModelLoad(uint32_t requestId);
        [[nodiscard]] bool CancelPendingModelLoadsAndWait();
        [[nodiscard]] uint32_t GetPendingAsyncModelLoadCount() const;
        [[nodiscard]] ResourceIO::ModelCacheReleaseResult ReleaseManagedModel(ModelHandle handle);
        void DetachUnusedModelIf(ModelHandle handle, const Delegate<bool>& tryQueueRelease);

        void CloseAndDrain();
        void ReopenAfterClear();

        void AdvanceGenerationForTesting();
        [[nodiscard]] bool SeedCurrentModelForTesting(const Container::String& logicalPath,
                                                      ModelHandle handle);

    private:
        friend class RenderResources;
        friend struct AssetRuntimeSnapshotReloadTestAccess;
        friend struct ModelAssetRuntimeShutdownTestAccess;

        [[nodiscard]] bool CanReloadSnapshotLocked() const;
        [[nodiscard]] ResourceIO::ModelCacheHandleBatch ApplyReloadSnapshotLocked(
            const Container::String& assetRoot,
            const Container::TSharedPtr<const Asset::AssetSystem>& assetSystem);
        void ReleaseRetiredAfterReload(ResourceIO::ModelCacheHandleBatch batch);
        [[nodiscard]] bool TryBuildPlan(const Container::String& logicalPath,
                                        ResourceIO::CookedModelLoadPlan& outPlan) const;
        [[nodiscard]] bool TryBuildPlanLocked(const Container::String& logicalPath,
                                              ResourceIO::CookedModelLoadPlan& outPlan) const;
        [[nodiscard]] bool IsRequestCurrent(const ResourceIO::ModelAsyncLoadQueue::RequestPtr& request) const;
        void ReleaseHandles(ResourceIO::ModelCacheHandleBatch batch);
        void ReleaseHandles(Container::VariableArray<ModelHandle> handles);
        void CloseForResourceClear();

        mutable Thread::Mutex m_AssetMutex;
        Container::TSharedPtr<const Asset::AssetSystem> m_AssetSystem;
        Container::String m_AssetRoot;
        TextureResources* m_pTextures = nullptr;
        MegaGeometryResources* m_pMegaGeometry = nullptr;
        uint64_t m_Generation = 0;
        bool m_bBound = false;
        bool m_bAcceptingRequests = false;
        bool m_bClosing = false;
        bool m_bTerminallyQuiesced = false;
        Delegate<void> m_AdmissionCloseHookForTesting;
        ResourceIO::ModelAsyncLoadQueue m_Queue;
        ResourceIO::ModelHandleCache m_Cache;
        Thread::Atomic<uint32_t> m_NextCacheHitRequestId{0x80000000u};
    };
} // namespace NorvesLib::Core::Rendering

#pragma once

#include "Rendering/RenderTypes.h"
#include "Rendering/TextureAssetTypes.h"
#include "Rendering/TextureAsyncTypes.h"

#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Delegate/Delegate.h"
#include "Thread/Atomic.h"
#include "Thread/ConditionVariable.h"
#include "Thread/Mutex.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::RHI
{
    class IDevice;
    class ITexture;
}

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
    struct AssetCookedRange;
}

namespace NorvesLib::Core::Rendering
{
    class GpuResourceStore;
    class TextureAsyncLoadQueue;
    class TextureAssetResolver;
    class TextureHandleCache;
    class RenderResources;
    struct TextureAssetLoadPlan;
    struct AssetRuntimeSnapshotReloadTestAccess;
    struct TextureAssetRuntimeShutdownTestAccess;

    class TextureAssetRuntime final
    {
    public:
        TextureAssetRuntime();
        ~TextureAssetRuntime();

        TextureAssetRuntime(const TextureAssetRuntime &) = delete;
        TextureAssetRuntime &operator=(const TextureAssetRuntime &) = delete;

        void Bind(RHI::IDevice *pDevice, GpuResourceStore *pGpuResources);
        void Unbind();
        void ClearRuntimeResources();

        TextureHandle CreateTexture(const TextureCreateInfo &createInfo,
                                    const void *data,
                                    size_t dataSize);
        TextureHandle LoadTexture(const Container::String &path);
        uint32_t LoadTextureAsync(
            const Container::String &path,
            NorvesLib::Core::Delegate<void, TextureHandle> callback = {},
            TextureColorEncoding colorEncoding = TextureColorEncoding::Default);
        [[nodiscard]] TextureHandle DetachCachedTexture(const Container::String &path,
                                                        TextureColorEncoding colorEncoding,
                                                        TextureHandle handle);
        uint32_t CreateTextureAsyncFromPixels(const TextureCreateInfo &createInfo,
                                              Container::VariableArray<uint8_t> pixels,
                                              NorvesLib::Core::Delegate<void, TextureHandle> onReady);
        bool IsAcceptingAsyncTextureRequests() const;
        uint64_t GetAsyncTextureCancelSerial() const;
        uint32_t FlushCompletedTextureLoads();
        uint32_t GetPendingAsyncLoadCount() const;

        bool SetTextureAssetRoot(const Container::String &assetRoot);
        bool LoadTextureAssetManifestFromJsonText(const Container::String &jsonText,
                                                  const Container::String &sourceName = Container::String());
        bool ResetTextureAssetManifest();
        bool SetTextureAssetFallbackMode(TextureAssetFallbackMode mode);

        [[nodiscard]] PreparedTextureAsset PrepareTextureAssetForWorker(
            const Container::String &requestPath,
            const Container::String &resolvedFallbackPath = {},
            const char *role = "worker",
            uint32_t requestId = 0);
        [[nodiscard]] bool IsPreparedTextureAssetCurrent(const PreparedTextureAsset &prepared) const;

        // 論理パスのクック済みのテクスチャが、パッケージファイルのどこにあるかを求める（VT の範囲読み用）。
        // 作成時に1回だけ呼ぶ（パッケージ全体を一度読んで位置を確かめる）。マニフェストが無い・クック済みが無い・
        // 圧縮したエントリのときは false。outAssetSystem は範囲読みのファイル読み込みを取り出すために返す。
        [[nodiscard]] bool ResolveCookedTextureRange(const Container::String &path,
                                                     Asset::AssetCookedRange &outRange,
                                                     Container::TSharedPtr<const Asset::AssetSystem> &outAssetSystem,
                                                     Container::String *pOutReason = nullptr);
        [[nodiscard]] TextureHandle FinalizePreparedTextureAsset(
            const PreparedTextureAsset &prepared,
            const char *role = "main_render",
            uint32_t requestId = 0);
        // 世代やキャッシュを参照せず、準備済みの画像を全常駐で登録する。呼び手が登録を所有する。
        [[nodiscard]] TextureHandle UploadPreparedTextureUncached(
            const PreparedTextureAsset &prepared,
            const char *role,
            uint32_t requestId);
        [[nodiscard]] bool TrySplitPreparedCookedTextureMip0RGBA8UNormLinear(
            const PreparedTextureAsset &prepared,
            PreparedCookedTextureMip0RGBA8UNormLinearSplit &outSplit,
            Container::String *pOutReason = nullptr,
            const char *role = "worker",
            uint32_t requestId = 0) const;

    private:
        friend class RenderResources;
        friend struct AssetRuntimeSnapshotReloadTestAccess;
        friend struct TextureAssetRuntimeShutdownTestAccess;

        [[nodiscard]] bool IsAcceptingAsyncTextureRequestsLocked() const;
        [[nodiscard]] bool CanReloadSnapshotLocked() const;
        void ApplyReloadSnapshotLocked(
            const Container::String& assetRoot,
            const Container::TSharedPtr<const Asset::AssetSystem>& candidate);
        [[nodiscard]] bool IsBound() const noexcept;
        TextureAssetResolver &GetTextureAssetResolverLocked();
        [[nodiscard]] TextureAssetLoadPlan BuildTextureLoadPlanLocked(
            const Container::String &path, TextureColorEncoding colorEncoding);
        TextureHandle RegisterUploadedTexture(Container::TSharedPtr<RHI::ITexture> rhiTexture,
                                              const TextureCreateInfo &createInfo);
        void ReleaseTexture(TextureHandle handle);
        struct PendingPixelTexture
        {
            uint32_t RequestId;
            TextureCreateInfo CreateInfo;
            Container::VariableArray<uint8_t> Pixels;
            NorvesLib::Core::Delegate<void, TextureHandle> OnReady;
        };

        uint32_t FlushPendingPixelTextures();
        void TakePendingPixelTextures(Container::VariableArray<PendingPixelTexture> &requests);
        void WaitForPixelTextureFlushes();
        void CloseAndWait();
        void CloseForResourceClear();
        void ReopenAfterClose();
        void ReopenAfterClear();

        RHI::IDevice *m_pDevice = nullptr;
        GpuResourceStore *m_pGpuResources = nullptr;

        // ロックはアセット、非同期キュー、テクスチャキャッシュの順に取る。
        // 画素要求のロックはアセットの下でも取れる。保持中に他のロックを取らず、呼び戻しも行わない。
        Container::TUniquePtr<TextureAssetResolver> m_TextureAssetResolver;
        Container::TUniquePtr<TextureHandleCache> m_TextureHandleCache;
        Container::TUniquePtr<TextureAsyncLoadQueue> m_TextureAsyncLoads;
        NorvesLib::Core::Delegate<void, const TextureAssetLoadPlan&> m_AsyncPlanBuiltBarrierForTesting;
        NorvesLib::Core::Delegate<void> m_AdmissionCloseHookForTesting;
        Thread::Atomic<uint64_t> m_AsyncTextureCancelSerial{0};
        bool m_bAcceptingAsyncLoads = false;
        bool m_bTerminallyQuiesced = false;
        mutable Thread::Mutex m_TextureAssetMutex;
        mutable Thread::Mutex m_PixelTextureMutex;
        Thread::ConditionVariable m_PixelTextureFlushFinished;
        uint32_t m_ActivePixelTextureFlushes = 0;
        uint32_t m_NextPixelTextureRequestId = 1;
        Container::VariableArray<PendingPixelTexture> m_PendingPixelTextures;
    };
}

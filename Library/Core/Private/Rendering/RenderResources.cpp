#include "Rendering/RenderResources.h"

#include "Asset/AssetPath.h"
#include "Asset/AssetSystem.h"
#include "Container/Deque.h"
#include "Logging/LogMacros.h"
#include "RHI/IBuffer.h"
#include "RHI/IDevice.h"
#include "RHI/IShader.h"
#include "RHI/ITexture.h"
#include "RHI/RHIErrors.h"
#include "Rendering/CookedVirtualTexture.h"
#include "Rendering/DrawCommand.h"
#include "Rendering/FramePacket.h"
#include "Rendering/GeometryPageRequestRing.h"
#include "Rendering/GeometryPageStreamer.h"
#include "Rendering/GeometryPool.h"
#include "Rendering/GpuResourceStore.h"
#include "Rendering/GpuRetireQueue.h"
#include "Rendering/MegaGeometryResourceStore.h"
#include "Rendering/MeshTypes.h"
#include "Rendering/ProceduralMeshGpuStore.h"
#include "Rendering/RenderMaterialStore.h"
#include "Rendering/SkinnedMeshGpuStore.h"
#include "Rendering/SparsePagePool.h"
#include "Rendering/TextureAssetLoader.h"
#include "Rendering/TextureAssetResolver.h"
#include "Rendering/TextureAssetRuntime.h"
#include "Rendering/TileUploader.h"
#include "Rendering/VideoMemoryBudgetLogGate.h"
#include "Rendering/VideoMemoryBudgetManager.h"
#include "Rendering/VirtualTextureFeedbackRing.h"
#include "Rendering/VirtualTextureRequestSet.h"
#include "Rendering/VirtualTextureStreamer.h"
#include "Resource/ModelAssetLoader.h"
#include "Resource/ModelAssetRuntime.h"
#include "Text/IdentityPool.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"

#include <chrono>
#include <cstdlib>
#include <exception>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        struct TextureRegistrationLifetime
        {
            Thread::Mutex Mutex;
            GpuResourceStore *Store = nullptr;
        };

        struct AnonymousTextureOwner
        {
            Container::TSharedPtr<TextureRegistrationLifetime> Lifetime;
            TextureHandle Handle;
            ~AnonymousTextureOwner()
            {
                if (Lifetime)
                {
                    Thread::ScopedLock lock(Lifetime->Mutex);
                    if (Lifetime->Store)
                    {
                        Lifetime->Store->ReleaseTexture(Handle);
                    }
                }
            }
        };

        struct MaterialTextureLifetime
        {
            Thread::Mutex Mutex;
            TextureResources *Textures = nullptr;
        };

        struct MaterialTextureOwner
        {
            Container::TSharedPtr<MaterialTextureLifetime> Lifetime;
            TextureHandle Handle;

            ~MaterialTextureOwner()
            {
                if (Lifetime)
                {
                    Thread::ScopedLock lock(Lifetime->Mutex);
                    if (Lifetime->Textures)
                    {
                        Lifetime->Textures->ReleaseTexture(Handle);
                    }
                }
            }
        };

        // 1フレームにジオメトリの区画の中身をリングへ積む量の上限（バイト）。リング（32
        // MiB）に収まる提出中の
        // 数フレーム分とテクスチャのタイルの分を残すため、フレームのコピー量の上限（24
        // MiB）より小さくする。
        constexpr uint64_t MegaGeometryUploadBytesPerFrame = 8ull * 1024ull * 1024ull;

        bool IsPreparedTextureAssetLooseFallbackStatus(PreparedTextureAssetStatus status)
        {
            return status == PreparedTextureAssetStatus::ManifestMissingLooseFallback ||
                   status == PreparedTextureAssetStatus::VariantMissingLooseFallback ||
                   status == PreparedTextureAssetStatus::DebugLooseFallback;
        }

        bool IsPreparedTextureAssetFailureStatus(PreparedTextureAssetStatus status)
        {
            switch (status)
            {
            case PreparedTextureAssetStatus::InvalidRequest:
            case PreparedTextureAssetStatus::InvalidPath:
            case PreparedTextureAssetStatus::AbsolutePathUnsupported:
            case PreparedTextureAssetStatus::ManifestInvalid:
            case PreparedTextureAssetStatus::CookedPackageReadFailed:
            case PreparedTextureAssetStatus::CookedPackageParseFailed:
            case PreparedTextureAssetStatus::CookedEntryMissing:
            case PreparedTextureAssetStatus::CookedEntryHashMismatch:
            case PreparedTextureAssetStatus::CookedTextureParseFailed:
                return true;
            case PreparedTextureAssetStatus::ManifestMissingLooseFallback:
            case PreparedTextureAssetStatus::VariantMissingLooseFallback:
            case PreparedTextureAssetStatus::DebugLooseFallback:
            case PreparedTextureAssetStatus::CookedReady:
            default:
                return false;
            }
        }
    }

    bool PreparedTextureAsset::HasCookedPayload() const noexcept
    {
        return Status == PreparedTextureAssetStatus::CookedReady && Payload != nullptr;
    }

    bool PreparedTextureAsset::ShouldUseLooseFallback() const noexcept
    {
        return IsPreparedTextureAssetLooseFallbackStatus(Status);
    }

    bool PreparedTextureAsset::Failed() const noexcept
    {
        return IsPreparedTextureAssetFailureStatus(Status);
    }

    struct RenderResources::Impl
    {
        Impl()
            : MaterialStore(Container::MakeUnique<RenderMaterialStore>(NextHandleId)),
              TextureAssets(Container::MakeUnique<TextureAssetRuntime>()),
              ModelAssets(Container::MakeUnique<ModelAssetRuntime>())
        {
        }

        Thread::Atomic<uint64_t> NextHandleId{1};
        // 資源の消去で登録済みのテクスチャがすべて消えるたびに増える。
        Thread::Atomic<uint64_t> TextureClearSerial{0};
        Container::TSharedPtr<RHI::IDevice> Device;
        // GpuResources より先に宣言する（各ストアが破棄された後に最後まで残る）。
        GpuRetireQueue RetireQueue;

        struct PendingRelease
        {
            TextureHandle Texture{};
            ModelHandle Model{};
            uint64_t RequestedAtFrame = 0;
        };
        Thread::Mutex PendingReleaseMutex;
        uint64_t RetireFrameCount = 0;
        Container::Deque<PendingRelease> PendingReleases;

        void QueueRelease(PendingRelease release)
        {
            Thread::ScopedLock lock(PendingReleaseMutex);
            release.RequestedAtFrame = RetireFrameCount;
            PendingReleases.push_back(release);
        }

        // sparse テクスチャへ結ぶ物理メモリのページ。sparse に対応しないデバイスでは作らない。
        // 期限の来た返却は RetireQueue を通ってここへ戻るので、Shutdown では RetireQueue を片付けてから手放す。
        Container::TUniquePtr<SparsePagePool> SparsePool;
        // ジオメトリが共有する DeviceLocal のバッファのプール。区画の期限の来た返却は RetireQueue を通ってここへ戻るので、
        // SparsePool と同じく Shutdown では RetireQueue を片付けてから手放す。
        Container::TUniquePtr<GeometryPool> GeometryBuffers;
        // プールの1つの塊の大きさ（Initialize の前に SetGeometryPoolBlockBytes で替えられる）。ページに分けたメッシュは
        // ページを自分と同じ塊にしか置けないので、メッシュの常駐部分で塊が埋まると見えている所のページも読めなくなる。
        // 256 MB では荒野の 100 区画の常駐部分だけで塊がほぼ埋まった。1 GB では荒野の崖の視点（約 3 GB の作業集合）で
        // 3 つの塊が使用中のページで満杯になり、ページを置けずに追い出しと読み直しが止まらなかったので 2 GB にする
        // （Initialize で storage buffer の 1 つの束縛の上限 maxStorageBufferRange に抑える）
        uint64_t GeometryPoolBlockBytes = 2048ull * 1024ull * 1024ull;
        // タイル・ミップテイルのデータと、ジオメトリの区画の中身を、ステージングのリング経由でテクスチャの領域・バッファへ書く経路。
        // リングのバッファは最初の書き込みまで作らない。GPU が止まってから手放す（Shutdown の WaitIdle の後）。
        Container::TUniquePtr<TileUploader> TileUpload;
        // VT の要求のバッファ（3つ）の読み戻しと集計。sparse に対応しないデバイスでは作らない。GPU が止まってから手放す。
        Container::TUniquePtr<VirtualTextureFeedbackRing> VtFeedback;
        // ジオメトリのページの要求のバッファ（3つ）の読み戻しと集計。GPU が止まってから手放す。
        Container::TUniquePtr<GeometryPageRequestRing> GeometryPageFeedback;
        // ジオメトリのページのストリーマ（窓口は MegaGeometryResources のストア）。ストアより先に手放す。
        Container::TUniquePtr<GeometryPageStreamer> GeometryPageStreaming;
        // ストリーマに渡すフレームの番号と、GEOMETRY_PAGES ログの間引き（RenderThread だけが進める）
        uint64_t GeometryPageFrame = 0;
        uint64_t GeometryPageLoggedFrame = 0;
        // 最後に GEOMETRY_PAGES に出した数（常駐・進行中の各段・追い出しのどれかが変わったら出し直す）
        GeometryPageStreamerStats GeometryPageLoggedStats;
        bool bGeometryPageLogged = false;
        // VRAM_POOLS に最後に出したジオメトリのページの追い出し数（変わったときにも出し直す）
        uint64_t GeometryLoggedEvictedPages = 0;
        // VT のストリーマと、その結び付け・コピーの窓口。ページのプール・リング・RetireQueue より先に手放す。
        Container::TUniquePtr<DeviceVirtualTextureGpu> VtGpu;
        Container::TUniquePtr<VirtualTextureStreamer> VtStreamer;
        // テクスチャのハンドルの番号から VT の表の添字へ
        mutable Thread::Mutex VtMutex;
        Container::UnorderedMap<uint64_t, uint32_t> VtIndexByTexture;
        Thread::Atomic<bool> bMaterialVirtualTextureEnabled{true};
#if NORVES_ENABLE_LOGGING
        Container::UnorderedSet<Identity, Identity::Hasher> WarnedMaterialPaths;
#endif
        Container::TSharedPtr<MaterialTextureLifetime> MaterialLifetime;

        // 固定のハンドルが指す画像。常駐待ちは無効、常駐後は自身か全常駐の画像を指す。
        struct MaterialTextureBinding
        {
            Identity CacheKey;
            uint64_t Generation;
            Container::TWeakPtr<MaterialTextureOwner> Owner;
            TextureHandle Resolved;
            Container::TSharedPtr<const void> UncachedOwner;
        };
        Container::UnorderedMap<uint64_t, MaterialTextureBinding> MaterialBindings;
        Container::UnorderedMap<Identity, TextureHandle, Identity::Hasher> MaterialHandles;
        Thread::Atomic<size_t> MaterialBindingCount{0};

        TextureHandle ResolveMaterialTexture(TextureHandle handle) const
        {
            if (MaterialBindingCount.Load() == 0)
            {
                return handle;
            }
            Thread::ScopedLock lock(VtMutex);
            const auto it = MaterialBindings.find(handle.Id);
            return it == MaterialBindings.end() ? handle : it->second.Resolved;
        }

        // ミップテイルの常駐を待っている VT（VtMutex で守る）
        struct PendingVirtualTexture
        {
            TextureHandle Handle;
            NorvesLib::Core::Delegate<void, TextureHandle> Callback;
            // 常駐を待った FlushCompletedTextureLoads の回数（打ち切りの判定）
            uint32_t WaitedPolls = 0;
            bool bMaterial = false;
            bool bTimedOut = false;
        };
        Container::VariableArray<PendingVirtualTexture> VtPendingReady;
        // ストリーマに渡すフレームの番号（RenderThread だけが進める）
        uint64_t VtFrame = 0;
        // 全タイルを走査せずに累計を読めるよう、RenderThread で各フレームの結び付け数を足す。
        uint64_t VtTilesBound = 0;
        // VT_STREAMER ログの間引き（RenderThread だけが触る）
        uint64_t VtLoggedFrame = 0;
        uint64_t VtLoggedResident = 0;
        // VRAM_POOLS に最後に出した VT の追い出し数・使用量（MB。変わったときにも出し直す）
        uint64_t VtLoggedEvictedTiles = 0;
        uint64_t VtLoggedUsedMb = 0;
        // VRAM_POOLS に最後に出した VSM のプールの量（MB。変わったときにも出し直す）
        uint64_t ShadowMapLoggedPoolMb = 0;
        Container::TUniquePtr<SkinnedMeshGpuStore> SkinnedMeshes;
        Container::TUniquePtr<GpuResourceStore> GpuResources;
        Container::TSharedPtr<TextureRegistrationLifetime> AnonymousTextureLifetime;
        Container::TUniquePtr<ProceduralMeshGpuStore> ProceduralMeshes;
        Container::TUniquePtr<RenderMaterialStore> MaterialStore;
        Container::TUniquePtr<MegaGeometryResourceStore> MegaGeometryResources;
        Container::TUniquePtr<TextureAssetRuntime> TextureAssets;
        Container::TUniquePtr<ModelAssetRuntime> ModelAssets;
        bool bInitialized = false;
        bool bShuttingDown = false;

        // VSM の物理ページのプールの確保量（バイト。RenderThread が書き、PollVideoMemoryBudget が読む）
        Thread::Atomic<uint64_t> ShadowMapPoolBytes{0};

        // VRAM の上限（MB。0 は上限なし）と、予算ログの間引き状態（GameThread だけが触る）
        uint64_t VideoMemoryCapMb = 0;
        VideoMemoryBudgetLogGate VideoMemoryLogGate;
        // 予算をプールへ割り振る計算と、その直近の結果（GameThread だけが触る）
        VideoMemoryBudgetManager VideoMemoryBudget;
        VideoMemoryBudgetResult VideoMemoryBudgetLast;
    };

    GpuResources::GpuResources(RenderResources *pOwner)
        : m_pOwner(pOwner)
    {
    }

    void GpuResources::SetShadowMapPoolBytes(uint64_t bytes)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl)
        {
            impl->ShadowMapPoolBytes.Store(bytes, std::memory_order_release);
        }
    }

    BufferHandle GpuResources::CreateBuffer(const BufferCreateInfo &createInfo)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->GpuResources)
        {
            return BufferHandle::Invalid();
        }

        return impl->GpuResources->CreateBuffer(createInfo);
    }

    BufferHandle GpuResources::CreateBuffer(const BufferCreateInfo &createInfo,
                                            const void *data,
                                            size_t dataSize)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->GpuResources)
        {
            return BufferHandle::Invalid();
        }

        return impl->GpuResources->CreateBuffer(createInfo, data, dataSize);
    }

    bool GpuResources::UpdateBuffer(BufferHandle handle,
                                    const void *data,
                                    size_t dataSize,
                                    size_t offset)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->UpdateBuffer(handle, data, dataSize, offset)
                   : false;
    }

    void GpuResources::ReleaseBuffer(BufferHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->GpuResources)
        {
            impl->GpuResources->ReleaseBuffer(handle);
        }
    }

    SamplerHandle GpuResources::GetDefaultSampler()
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetDefaultSampler()
                   : SamplerHandle::Invalid();
    }

    SamplerHandle GpuResources::GetPointSampler()
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetPointSampler()
                   : SamplerHandle::Invalid();
    }

    void GpuResources::ReleaseSampler(SamplerHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->GpuResources)
        {
            impl->GpuResources->ReleaseSampler(handle);
        }
    }

    ShaderHandle GpuResources::CreateShader(const ShaderCreateInfo &createInfo)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->CreateShader(createInfo)
                   : ShaderHandle::Invalid();
    }

    ShaderHandle GpuResources::LoadShader(const Container::String &path, ShaderStage stage)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->LoadShader(path, stage)
                   : ShaderHandle::Invalid();
    }

    void GpuResources::ReleaseShader(ShaderHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->GpuResources)
        {
            impl->GpuResources->ReleaseShader(handle);
        }
    }

    VertexLayoutHandle GpuResources::RegisterVertexLayout(const VertexLayout &layout)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->RegisterVertexLayout(layout)
                   : VertexLayoutHandle::Invalid();
    }

    const VertexLayout *GpuResources::GetVertexLayout(VertexLayoutHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetVertexLayout(handle)
                   : nullptr;
    }

    RHI::IBuffer *GpuResources::GetRHIBuffer(BufferHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetRHIBuffer(handle)
                   : nullptr;
    }

    RHI::IShader *GpuResources::GetRHIShader(ShaderHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetRHIShader(handle)
                   : nullptr;
    }

    ResourceStats GpuResources::GetResourceStats() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->GpuResources)
        {
            return ResourceStats();
        }

        ResourceStats stats = impl->GpuResources->GetResourceStats();
        if (impl->SparsePool)
        {
            const SparsePagePool::Stats pool = impl->SparsePool->GetStats();
            stats.SparsePoolCapacityBytes = static_cast<size_t>(pool.CapacityBytes);
            stats.SparsePoolUsedBytes = static_cast<size_t>(pool.UsedBytes);
        }
        if (impl->GeometryBuffers)
        {
            const GeometryPoolStats pool = impl->GeometryBuffers->GetStats();
            stats.GeometryPoolCapacityBytes = static_cast<size_t>(pool.CapacityBytes);
            stats.GeometryPoolUsedBytes = static_cast<size_t>(pool.UsedBytes);
        }
        if (impl->ProceduralMeshes)
        {
            impl->ProceduralMeshes->GetBufferUsage(stats.MeshBufferCount, stats.MeshBufferBytes);
        }
        return stats;
    }

    TextureResources::TextureResources(RenderResources *pOwner)
        : m_pOwner(pOwner)
    {
    }

    TextureHandle TextureResources::CreateTexture(const TextureCreateInfo &createInfo)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->GpuResources)
        {
            return TextureHandle::Invalid();
        }

        return impl->GpuResources->CreateTexture(createInfo);
    }

    TextureHandle TextureResources::CreateTexture(const TextureCreateInfo &createInfo,
                                                  const void *data,
                                                  size_t dataSize)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->CreateTexture(createInfo, data, dataSize)
                   : TextureHandle::Invalid();
    }

    TextureHandle TextureResources::LoadTexture(const Container::String &path)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->LoadTexture(path)
                   : TextureHandle::Invalid();
    }

    uint32_t TextureResources::LoadTextureAsync(
        const Container::String &path,
        NorvesLib::Core::Delegate<void, TextureHandle> callback,
        TextureColorEncoding colorEncoding)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->LoadTextureAsync(path, std::move(callback), colorEncoding)
                   : 0;
    }

    void TextureResources::SetMaterialVirtualTextureEnabled(bool bEnabled)
    {
        m_pOwner->m_Impl->bMaterialVirtualTextureEnabled.Store(bEnabled);
    }

    bool TextureResources::IsMaterialVirtualTextureEnabled() const
    {
        return m_pOwner->m_Impl->bMaterialVirtualTextureEnabled.Load();
    }

    TextureHandle TextureResources::SelectMaterialVirtualTexture(const Container::String &path, TextureColorEncoding colorEncoding,
                                                                  const char *preparedLogicalPath, bool bTailTimedOut)
    {
        auto fallback = [&](const char *reason, const char *message) -> TextureHandle
        {
#if NORVES_ENABLE_LOGGING
            // 準備済みの画像とパスでの要求で、同じ論理パスの警告を共有する。
            const auto normalized = Asset::AssetPath::Normalize(path.c_str());
            const char *logicalPath = preparedLogicalPath ? preparedLogicalPath
                                                          : (normalized.HasLogicalPath() ? normalized.GetLogicalPath().c_str() : path.c_str());
            auto &impl = *m_pOwner->m_Impl;
            const Identity key(logicalPath);
            {
                Thread::ScopedLock lock(impl.VtMutex);
                if (!impl.WarnedMaterialPaths.insert(key).second)
                {
                    return {};
                }
            }
            NORVES_LOG_WARNING("TextureResources", "VT_FALLBACK path=%s reason=%s %s", logicalPath, reason, message);
#endif
            return {};
        };

        if (bTailTimedOut)
        {
            return fallback("tail_not_resident", "VTのミップテイルが常駐しないため、全常駐で読みます");
        }
        if (!SupportsVirtualTexture())
        {
            return fallback("unsupported", "装置がVTに対応していないため、全常駐で読みます");
        }
        const TextureHandle handle = CreateVirtualTexture(path, nullptr, colorEncoding);
        return handle.IsValid() ? handle : fallback("create_failed", "VTを作れないため、全常駐で読みます");
    }

    void TextureResources::LoadMaterialTextureAsync(MaterialTextureRequest request,
                                                    NorvesLib::Core::Delegate<void, const MaterialTextureResult &> callback)
    {
        if (!callback.IsBound())
        {
            return;
        }
        // 取り消しの確認中に設定が変わっても、呼び出し時の値を使う。
        const bool bMaterialVirtualTextureEnabled = IsMaterialVirtualTextureEnabled();
        if (request.IsCancelled.InvokeIfBound())
        {
            callback.Invoke({});
            return;
        }

        const TextureHandle vt = request.bPreferVirtualTexture && bMaterialVirtualTextureEnabled
                                     ? SelectMaterialVirtualTexture(request.Path, request.ColorEncoding)
                                     : TextureHandle::Invalid();
        auto finish = [this, request = std::move(request), callback = std::move(callback), vt](TextureHandle ready)
        {
            if (request.IsCancelled.InvokeIfBound())
            {
                if (ready.IsValid())
                {
                    ReleaseTexture(ready);
                }
                callback.Invoke({});
                return;
            }
            if (ready.IsValid())
            {
                callback.Invoke({ready, true});
                return;
            }
            if (vt.IsValid())
            {
                SelectMaterialVirtualTexture(request.Path, request.ColorEncoding, nullptr, true);
            }

            // 戻り値 0 はキャッシュからの同期通知と受付拒否の両方を表す。
            auto notified = Container::MakeShared<bool>(false);
            auto onLoaded = [callback, cancelled = request.IsCancelled, notified](TextureHandle handle)
            {
                *notified = true;
                callback.Invoke({cancelled.InvokeIfBound() ? TextureHandle::Invalid() : handle, false});
            };
            if (LoadTextureAsync(request.Path, std::move(onLoaded), request.ColorEncoding) == 0 && !*notified)
            {
                callback.Invoke({});
            }
        };
        if (!vt.IsValid())
        {
            finish({});
            return;
        }
        auto &impl = *m_pOwner->m_Impl;
        RenderResources::Impl::PendingVirtualTexture pending;
        pending.Handle = vt;
        pending.Callback = std::move(finish);
        pending.bMaterial = true;
        Thread::ScopedLock lock(impl.VtMutex);
        impl.VtPendingReady.push_back(std::move(pending));
    }

    bool TextureResources::CreateMaterialTexture(const PreparedTextureAsset &prepared, bool bUseVirtualTexture,
                                                 TextureHandle &outHandle, Container::TSharedPtr<const void> &outOwner,
                                                 const char *role, uint32_t requestId)
    {
        outHandle = {};
        // 出力先が同じ画像の最後の所有者でも、共有の判定が済むまで保持する。
        auto previousOwner = std::move(outOwner);
        if (!prepared.HasCookedPayload() || !IsPreparedTextureAssetCurrent(prepared))
        {
            return false;
        }

        if (!bUseVirtualTexture)
        {
            outHandle = FinalizePreparedTextureAsset(prepared, role, requestId);
            return outHandle.IsValid();
        }

        auto &impl = *m_pOwner->m_Impl;
        const Identity key(prepared.CacheKey);
        {
            Thread::ScopedLock lock(impl.VtMutex);
            const auto found = impl.MaterialHandles.find(key);
            if (found != impl.MaterialHandles.end())
            {
                const auto &binding = impl.MaterialBindings.at(found->second.Id);
                if (binding.Generation == prepared.Generation)
                {
                    outOwner = binding.Owner.lock();
                    if (outOwner)
                    {
                        outHandle = found->second;
                        return true;
                    }
                }
            }
        }

        auto owner = Container::MakeShared<MaterialTextureOwner>();
        const TextureHandle vt = prepared.Payload->Texture.bTiled
                                     ? SelectMaterialVirtualTexture(prepared.RequestPath, TextureColorEncoding::Default,
                                                                    prepared.LogicalPath.c_str())
                                     : TextureHandle::Invalid();
        if (!vt.IsValid())
        {
            outHandle = FinalizePreparedTextureAsset(prepared, role, requestId);
            return outHandle.IsValid();
        }

        owner->Lifetime = impl.MaterialLifetime;
        owner->Handle = vt;
        RenderResources::Impl::PendingVirtualTexture pending;
        pending.Handle = vt;
        pending.bMaterial = true;
        pending.Callback = [this, weak = Container::TWeakPtr<MaterialTextureOwner>(owner), prepared,
                            roleName = Container::String(role ? role : "main_render"), requestId](TextureHandle ready)
        {
            // 待ち一覧から取り出した後にも所有者は消えうる。最後の参照はロックの外で手放す。
            auto live = weak.lock();
            if (!live)
            {
                return;
            }
            auto &resources = *m_pOwner->m_Impl;
            Container::TSharedPtr<const void> uncachedOwner;
            if (!ready.IsValid())
            {
                SelectMaterialVirtualTexture(prepared.RequestPath, TextureColorEncoding::Default, prepared.LogicalPath.c_str(), true);
                if (IsPreparedTextureAssetCurrent(prepared))
                {
                    ready = FinalizePreparedTextureAsset(prepared, roleName.c_str(), requestId);
                }
                else
                {
                    // 新しい世代のキャッシュには触れず、要求が保持する全ミップを使う。
                    ready = resources.TextureAssets->UploadPreparedTextureUncached(prepared, roleName.c_str(), requestId);
                    uncachedOwner = AdoptAnonymousTexture(ready);
                    if (ready.IsValid() && !uncachedOwner)
                    {
                        ReleaseTextureStorage(ready);
                        ready = {};
                    }
                }
                if (!ready.IsValid())
                {
                    NORVES_LOG_ERROR("TextureResources", "全常駐の材質画像を作れません path=%s",
                                     prepared.LogicalPath.c_str());
                }
            }
            // 登録が消えていても、引き取り手のない画像はロックを解いてから手放す。
            Thread::ScopedLock lock(resources.VtMutex);
            const auto it = resources.MaterialBindings.find(live->Handle.Id);
            if (it != resources.MaterialBindings.end())
            {
                it->second.Resolved = ready;
                it->second.UncachedOwner.swap(uncachedOwner);
            }
        };
        {
            Thread::ScopedLock lock(impl.VtMutex);
            using Binding = RenderResources::Impl::MaterialTextureBinding;
            impl.MaterialBindings.emplace(vt.Id, Binding{key, prepared.Generation, owner, {}, {}});
            impl.MaterialBindingCount.Store(impl.MaterialBindings.size());
            impl.MaterialHandles[key] = vt;
            impl.VtPendingReady.push_back(std::move(pending));
        }
        outHandle = vt;
        outOwner = std::move(owner);
        return true;
    }

    void TextureResources::ReleaseCachedTexture(
        const Container::String &path, TextureColorEncoding colorEncoding, TextureHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->TextureAssets)
        {
            const auto detached = impl->TextureAssets->DetachCachedTexture(path, colorEncoding, handle);
            if (detached.IsValid())
            {
                impl->QueueRelease({.Texture = detached});
            }
        }
    }

    uint32_t TextureResources::CreateTextureAsyncFromPixels(
        const TextureCreateInfo &createInfo,
        Container::VariableArray<uint8_t> pixels,
        NorvesLib::Core::Delegate<void, TextureHandle> onReady)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->CreateTextureAsyncFromPixels(createInfo, std::move(pixels), std::move(onReady))
                   : 0;
    }

    bool TextureResources::IsAcceptingAsyncTextureRequests() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets && impl->TextureAssets->IsAcceptingAsyncTextureRequests();
    }

    uint64_t TextureResources::GetAsyncTextureCancelSerial() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets ? impl->TextureAssets->GetAsyncTextureCancelSerial() : 0;
    }

    uint64_t TextureResources::GetTextureClearSerial() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl ? impl->TextureClearSerial.Load(std::memory_order_acquire) : 0;
    }

    uint32_t TextureResources::FlushCompletedTextureLoads()
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        uint32_t processed = impl && impl->TextureAssets
                                 ? impl->TextureAssets->FlushCompletedTextureLoads()
                                 : 0;
        if (!impl || !impl->VtStreamer)
        {
            return processed;
        }

        // ミップテイルが常駐した VT（または待ち切れなかった VT）を、ロックの外で通知する
        // （callback が新しい読み込みを始めても VtMutex を持たないようにする）。
        // 常駐の判定は RenderThread が進めるストリーマの状態を見るだけなので、描画の同期を要さない。
        constexpr uint32_t kMaxWaitedPolls = 1800;
        using Pending = RenderResources::Impl::PendingVirtualTexture;
        Container::VariableArray<Pending> completions;
        const uint64_t clearSerial = GetTextureClearSerial();
        {
            Thread::ScopedLock lock(impl->VtMutex);
            for (size_t i = 0; i < impl->VtPendingReady.size();)
            {
                RenderResources::Impl::PendingVirtualTexture &pending = impl->VtPendingReady[i];
                const auto indexIt = impl->VtIndexByTexture.find(pending.Handle.Id);
                const bool bReady = indexIt != impl->VtIndexByTexture.end() &&
                                    impl->VtStreamer->IsMipTailResident(indexIt->second);
                const bool bTimedOut = !bReady && ++pending.WaitedPolls >= kMaxWaitedPolls;
                if (bReady || bTimedOut)
                {
                    pending.bTimedOut = bTimedOut;
                    completions.push_back(std::move(pending));
                    impl->VtPendingReady.erase(impl->VtPendingReady.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                ++i;
            }
        }
        for (Pending &completion : completions)
        {
            if (completion.bMaterial && clearSerial != GetTextureClearSerial())
            {
                continue;
            }
            TextureHandle result = completion.Handle;
            if (completion.bTimedOut)
            {
                if (!completion.bMaterial)
                {
                    NORVES_LOG_ERROR("RenderResources",
                                     "VTのミップテイルが常駐しないため、VTを解放して全常駐へ戻します"
                                     " handle=%llu",
                                     static_cast<unsigned long long>(completion.Handle.Id));
                }
                // 全常駐の画像に切り替えるため、固定ハンドルの登録は残す。
                ReleaseTextureStorage(completion.Handle);
                result = TextureHandle::Invalid();
            }
            if (completion.Callback.IsBound())
            {
                completion.Callback.Invoke(result);
            }
            ++processed;
        }
        return processed;
    }

    uint32_t TextureResources::GetPendingAsyncLoadCount() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        uint32_t count = impl && impl->TextureAssets
                             ? impl->TextureAssets->GetPendingAsyncLoadCount()
                             : 0;
        if (impl)
        {
            Thread::ScopedLock lock(impl->VtMutex);
            count += static_cast<uint32_t>(impl->VtPendingReady.size());
        }
        return count;
    }

    bool TextureResources::SetTextureAssetRoot(const Container::String &assetRoot)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->SetTextureAssetRoot(assetRoot)
                   : false;
    }

    bool TextureResources::LoadTextureAssetManifestFromJsonText(
        const Container::String &jsonText,
        const Container::String &sourceName)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->LoadTextureAssetManifestFromJsonText(jsonText, sourceName)
                   : false;
    }

    bool TextureResources::ResetTextureAssetManifest()
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->ResetTextureAssetManifest()
                   : false;
    }

    bool TextureResources::SetTextureAssetFallbackMode(TextureAssetFallbackMode mode)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->SetTextureAssetFallbackMode(mode)
                   : false;
    }

    PreparedTextureAsset TextureResources::PrepareTextureAssetForWorker(
        const Container::String &requestPath,
        const Container::String &resolvedFallbackPath,
        const char *role,
        uint32_t requestId)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->PrepareTextureAssetForWorker(
                         requestPath,
                         resolvedFallbackPath,
                         role,
                         requestId)
                   : PreparedTextureAsset();
    }

    bool TextureResources::IsPreparedTextureAssetCurrent(const PreparedTextureAsset &prepared) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->IsPreparedTextureAssetCurrent(prepared)
                   : false;
    }

    TextureHandle TextureResources::FinalizePreparedTextureAsset(
        const PreparedTextureAsset &prepared,
        const char *role,
        uint32_t requestId)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->FinalizePreparedTextureAsset(prepared, role, requestId)
                   : TextureHandle::Invalid();
    }

    bool TextureResources::TrySplitPreparedCookedTextureMip0RGBA8UNormLinear(
        const PreparedTextureAsset &prepared,
        PreparedCookedTextureMip0RGBA8UNormLinearSplit &outSplit,
        Container::String *pOutReason,
        const char *role,
        uint32_t requestId) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->TextureAssets
                   ? impl->TextureAssets->TrySplitPreparedCookedTextureMip0RGBA8UNormLinear(
                         prepared,
                         outSplit,
                         pOutReason,
                         role,
                         requestId)
                   : false;
    }

    TextureHandle TextureResources::RegisterExternalTexture(
        Container::TSharedPtr<RHI::ITexture> rhiTexture,
        const Container::String &debugName)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->GpuResources || !rhiTexture)
        {
            return TextureHandle::Invalid();
        }

        return impl->GpuResources->RegisterExternalTexture(std::move(rhiTexture), debugName);
    }

    Container::TSharedPtr<const void> TextureResources::AdoptAnonymousTexture(TextureHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->AnonymousTextureLifetime || !handle.IsValid())
        {
            return {};
        }
        try
        {
            auto owner = Container::MakeShared<AnonymousTextureOwner>();
            owner->Lifetime = impl->AnonymousTextureLifetime;
            owner->Handle = handle;
            return owner;
        }
        catch (...)
        {
            impl->GpuResources->ReleaseTexture(handle);
            throw;
        }
    }

    void TextureResources::ReleaseTexture(TextureHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->MaterialBindingCount.Load() != 0)
        {
            NorvesLib::Core::Delegate<void, TextureHandle> discarded;
            Container::TSharedPtr<const void> uncachedOwner;
            Thread::ScopedLock lock(impl->VtMutex);
            const auto binding = impl->MaterialBindings.find(handle.Id);
            if (binding != impl->MaterialBindings.end())
            {
                const auto found = impl->MaterialHandles.find(binding->second.CacheKey);
                if (found != impl->MaterialHandles.end() && found->second == handle)
                {
                    impl->MaterialHandles.erase(found);
                }
                uncachedOwner = std::move(binding->second.UncachedOwner);
                impl->MaterialBindings.erase(binding);
                impl->MaterialBindingCount.Store(impl->MaterialBindings.size());
                for (auto it = impl->VtPendingReady.begin(); it != impl->VtPendingReady.end(); ++it)
                {
                    if (it->Handle == handle)
                    {
                        discarded = std::move(it->Callback);
                        impl->VtPendingReady.erase(it);
                        break;
                    }
                }
            }
        }
        ReleaseTextureStorage(handle);
    }

    void TextureResources::ReleaseTextureStorage(TextureHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->VtStreamer)
        {
            // VT なら先にストリーマの登録を解く（結んだページは最後に使った提出の完了までプールへ戻らない）
            uint32_t virtualIndex = 0;
            bool bVirtual = false;
            {
                Thread::ScopedLock lock(impl->VtMutex);
                const auto it = impl->VtIndexByTexture.find(handle.Id);
                if (it != impl->VtIndexByTexture.end())
                {
                    virtualIndex = it->second;
                    bVirtual = true;
                    impl->VtIndexByTexture.erase(it);
                }
            }
            if (bVirtual)
            {
                impl->VtStreamer->UnregisterTexture(virtualIndex);
            }
        }
        if (impl && impl->GpuResources)
        {
            impl->GpuResources->ReleaseTexture(handle);
        }
    }

    TextureHandle TextureResources::CreateVirtualTexture(const Container::String &path, uint32_t *pOutVirtualTextureIndex,
                                                         TextureColorEncoding colorEncoding)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->GpuResources || !impl->TextureAssets)
        {
            return TextureHandle::Invalid();
        }
        if (!impl->VtStreamer)
        {
            NORVES_LOG_ERROR("RenderResources",
                             "VTを作れません: デバイスが sparse に対応していません texture=%s",
                             path.c_str());
            return TextureHandle::Invalid();
        }

        TextureHandle handle;
        // 添字を表に書き込むまでは、ストリーマの登録を直接解く。
        uint32_t pendingIndex = VirtualTextureStreamer::InvalidIndex;
        auto rollback = [&]()
        {
            if (pendingIndex != VirtualTextureStreamer::InvalidIndex)
            {
                impl->VtStreamer->UnregisterTexture(pendingIndex);
            }
            if (handle.IsValid())
            {
                ReleaseTextureStorage(handle);
            }
        };
        try
        {
            Asset::AssetCookedRange range;
            Container::TSharedPtr<const Asset::AssetSystem> assetSystem;
            Container::String reason;
            if (!impl->TextureAssets->ResolveCookedTextureRange(path, range, assetSystem, &reason))
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "VTを作れません: クック済みのテクスチャの位置を求められません "
                                 "texture=%s reason=%s",
                                 path.c_str(), reason.c_str());
                return TextureHandle::Invalid();
            }

            CookedVirtualTexturePlan plan;
            // 全常駐で読むクック済みと同じ標本値にするため、sRGB を UNORM として上げる互換設定も合わせる
            // （sRGB の色を求められたときは sRGB の形式のまま作る）
            const bool bTreatSrgbAsLinear =
                assetSystem->GetTreatSrgbTexturesAsLinear() && colorEncoding != TextureColorEncoding::Srgb;
            if (!PrepareCookedVirtualTexture(assetSystem->GetCookedFileReader(), range.Request, range.BaseOffset, range.Size,
                                             path, plan, &reason, bTreatSrgbAsLinear))
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "VTを作れません: クック済みのテクスチャを開けません "
                                 "texture=%s reason=%s",
                                 path.c_str(), reason.c_str());
                return TextureHandle::Invalid();
            }

            handle = impl->GpuResources->CreateTexture(plan.CreateInfo);
            if (!handle.IsValid())
            {
                return TextureHandle::Invalid();
            }

            VirtualTextureRegistration registration;
            registration.Texture = impl->GpuResources->GetRHITexturePtr(handle);
            registration.Format = plan.Format;
            registration.Width = plan.Width;
            registration.Height = plan.Height;
            registration.Source = std::move(plan.Source);
            registration.TailData = std::move(plan.TailData);
            const uint32_t index = impl->VtStreamer->RegisterTexture(std::move(registration));
            if (index == VirtualTextureStreamer::InvalidIndex)
            {
                impl->GpuResources->ReleaseTexture(handle);
                return TextureHandle::Invalid();
            }

            {
                pendingIndex = index;
                Thread::ScopedLock lock(impl->VtMutex);
                impl->VtIndexByTexture[handle.Id] = index;
                pendingIndex = VirtualTextureStreamer::InvalidIndex;
            }
            {
                const RHI::ITexture *created = impl->GpuResources->GetRHITexture(handle);
                LOG_INFO("VT_CREATE path=%s size=%ux%u mips=%u rhi_format=%u "
                         "create_format=%u index=%u",
                         path.c_str(), static_cast<unsigned>(created ? created->GetWidth() : 0),
                         static_cast<unsigned>(created ? created->GetHeight() : 0),
                         static_cast<unsigned>(created ? created->GetMipLevels() : 0),
                         static_cast<unsigned>(created ? created->GetFormat() : RHI::Format::UNKNOWN),
                         static_cast<unsigned>(registration.Format), static_cast<unsigned>(index));
            }
            // 要求のバッファを確保して有効にする。有効にできないと材質が要求を書けず、ミップテイルより細かいタイルが
            // 結ばれないままぼけるので、VT を解放して失敗として返す（呼び出し側が全常駐へ戻す）。
            if (!EnableVirtualTextureFeedback())
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "VTを作れません: "
                                 "フィードバックを有効にできないため、VTを解放します texture=%s",
                                 path.c_str());
                ReleaseTextureStorage(handle);
                return TextureHandle::Invalid();
            }
            if (pOutVirtualTextureIndex != nullptr)
            {
                *pOutVirtualTextureIndex = index;
            }
            return handle;
        }
        catch (const RHI::DeviceLostError &)
        {
            rollback();
            throw;
        }
        catch (const std::exception &exception)
        {
            rollback();
            if (impl->Device && impl->Device->IsDeviceLost())
            {
                throw;
            }
            NORVES_LOG_ERROR("RenderResources", "VTを作れません texture=%s reason=%s", path.c_str(), exception.what());
            return TextureHandle::Invalid();
        }
    }

    bool TextureResources::TryGetVirtualTextureIndex(TextureHandle handle, uint32_t &outIndex) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl)
        {
            return false;
        }
        Thread::ScopedLock lock(impl->VtMutex);
        const auto it = impl->VtIndexByTexture.find(handle.Id);
        if (it == impl->VtIndexByTexture.end())
        {
            return false;
        }
        outIndex = it->second;
        return true;
    }

    bool TextureResources::EnableVirtualTextureFeedback()
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->VtFeedback || !impl->Device || !impl->Device->GetCapabilities().SupportsVirtualTextureFeedback())
        {
            return false;
        }
        return impl->VtFeedback->SetEnabled(true);
    }

    TextureResources::VirtualTextureFeedbackTarget TextureResources::GetVirtualTextureFeedbackTarget() const
    {
        VirtualTextureFeedbackTarget target;
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->VtFeedback || !impl->Device || !impl->Device->GetCapabilities().SupportsVirtualTextureFeedback())
        {
            return target;
        }
        target.Buffer = impl->VtFeedback->GetCurrentBuffer();
        if (target.Buffer)
        {
            target.bWriting = true;
            target.Bytes = impl->VtFeedback->GetBufferBytes();
            target.Frame = impl->VtFeedback->GetFrameCounter();
            return target;
        }
        target.Buffer = impl->VtFeedback->GetIdleBuffer();
        target.Bytes = VirtualTextureFeedbackRing::IdleBufferBytes;
        return target;
    }

    bool TextureResources::IsVirtualTextureReady(TextureHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        uint32_t index = 0;
        return impl && impl->VtStreamer && TryGetVirtualTextureIndex(handle, index) &&
               impl->VtStreamer->IsMipTailResident(index);
    }

    bool TextureResources::SupportsVirtualTexture() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        // 材質が要求を書けること（フィードバックの対応）も要る。無いデバイスの VT はミップテイルのまま粗く描かれ続ける。
        return impl && impl->bInitialized && impl->VtStreamer && impl->TextureAssets && impl->VtFeedback && impl->Device &&
               impl->Device->GetCapabilities().SupportsVirtualTextureFeedback();
    }

    bool TextureResources::CreateVirtualTextureAsync(const Container::String &path,
                                                     NorvesLib::Core::Delegate<void, TextureHandle> callback,
                                                     TextureColorEncoding colorEncoding)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!SupportsVirtualTexture())
        {
            return false;
        }
        const TextureHandle handle = CreateVirtualTexture(path, nullptr, colorEncoding);
        if (!handle.IsValid())
        {
            return false;
        }

        RenderResources::Impl::PendingVirtualTexture pending;
        pending.Handle = handle;
        pending.Callback = std::move(callback);
        Thread::ScopedLock lock(impl->VtMutex);
        impl->VtPendingReady.push_back(std::move(pending));
        return true;
    }

    bool TextureResources::IsVirtualTextureStreamingIdle() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->VtStreamer)
        {
            return true;
        }
        {
            Thread::ScopedLock lock(impl->VtMutex);
            if (impl->VtIndexByTexture.empty())
            {
                return true;
            }
            if (!impl->VtPendingReady.empty())
            {
                return false;
            }
        }
        const VirtualTextureStreamerStats stats = impl->VtStreamer->GetStats();
        return stats.WantedTiles == 0 && stats.ReadingTiles == 0 && stats.ReadyTiles == 0;
    }

    uint64_t TextureResources::GetVirtualTextureTilesBound() const
    {
        const auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->VtStreamer)
        {
            return 0;
        }
        Thread::ScopedLock lock(impl->VtMutex);
        return impl->VtIndexByTexture.empty() ? 0 : impl->VtTilesBound;
    }

    RHI::ITexture *TextureResources::GetRHITexture(TextureHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetRHITexture(impl->ResolveMaterialTexture(handle))
                   : nullptr;
    }

    Container::TSharedPtr<RHI::ITexture> TextureResources::GetRHITexturePtr(TextureHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GpuResources
                   ? impl->GpuResources->GetRHITexturePtr(impl->ResolveMaterialTexture(handle))
                   : nullptr;
    }

    MaterialResources::MaterialResources(RenderResources *pOwner)
        : m_pOwner(pOwner)
    {
    }

    MaterialHandle MaterialResources::Create(const MaterialCreateData &createInfo)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MaterialStore
                   ? impl->MaterialStore->CreateMaterial(createInfo)
                   : MaterialHandle::Invalid();
    }

    const MaterialResourceData *MaterialResources::GetData(MaterialHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MaterialStore
                   ? impl->MaterialStore->GetMaterialData(handle)
                   : nullptr;
    }

    bool MaterialResources::Update(MaterialHandle handle, const MaterialCreateData &createInfo)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        const bool bUpdated = impl && impl->MaterialStore
                                  ? impl->MaterialStore->UpdateMaterial(handle, createInfo)
                                  : false;
        if (bUpdated)
        {
            // 同じ handle のまま中身（ブレンドなど）が変わった。使っている行の proxy を作り直させる
            m_pOwner->ChangeLog().Notify(RenderResourceKind::Material, handle.Id);
        }
        return bUpdated;
    }

    void MaterialResources::Release(MaterialHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->MaterialStore && m_pOwner)
        {
            impl->MaterialStore->ReleaseMaterial(handle, m_pOwner->Textures());
            m_pOwner->ChangeLog().Notify(RenderResourceKind::Material, handle.Id);
        }
    }

    ResourceChangeLog *MaterialResources::GetChangeLog() const
    {
        return m_pOwner ? &m_pOwner->ChangeLog() : nullptr;
    }

    size_t MaterialResources::GetCount() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MaterialStore ? impl->MaterialStore->GetMaterialCount() : 0;
    }

    MaterialHandle MaterialResources::CreateNeural(const NeuralMaterialDesc &desc)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->Device || !impl->MaterialStore || !m_pOwner)
        {
            return MaterialHandle::Invalid();
        }

        return impl->MaterialStore->CreateNeuralMaterial(impl->Device.get(), m_pOwner->Textures(), desc);
    }

    Container::VariableArray<NeuralMaterialResource *> MaterialResources::GetNeuralResources() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MaterialStore
                   ? impl->MaterialStore->GetNeuralMaterialResources()
                   : Container::VariableArray<NeuralMaterialResource *>();
    }

    MeshResources::MeshResources(RenderResources *pOwner)
        : m_pOwner(pOwner)
    {
    }

    bool MeshResources::Register(MeshDataHandle handle,
                                 const void *vertices,
                                 size_t vertexSize,
                                 const uint32_t *indices,
                                 uint32_t indexCount)
    {
        return Register(handle, vertices, vertexSize, indices, indexCount, nullptr, 0);
    }

    bool MeshResources::Register(MeshDataHandle handle,
                                 const void *vertices,
                                 size_t vertexSize,
                                 const uint32_t *indices,
                                 uint32_t indexCount,
                                 const SubMesh* subMeshes,
                                 uint32_t subMeshCount)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl ||
            !impl->bInitialized ||
            !impl->Device ||
            !impl->ProceduralMeshes ||
            !handle.IsValid() ||
            !vertices ||
            !indices ||
            indexCount == 0 ||
            (subMeshCount > 0 && subMeshes == nullptr))
        {
            return false;
        }

        try
        {
            const bool bRegistered = impl->ProceduralMeshes->RegisterMesh(handle,
                                                                         vertices,
                                                                         vertexSize,
                                                                         indices,
                                                                         indexCount,
                                                                         subMeshes,
                                                                         subMeshCount);
            if (bRegistered)
            {
                // 行が先に handle を持っていた場合、境界と部分メッシュの範囲がこの登録で決まる
                m_pOwner->ChangeLog().Notify(RenderResourceKind::Mesh, handle.Id);
            }
            return bRegistered;
        }
        catch (...)
        {
            // RegisterMesh は登録を始めるときに同じ ID の行を消す。
            // この呼び出しが入れた行があれば、ここで取り除く。
            impl->ProceduralMeshes->UnregisterMesh(handle);
            throw;
        }
    }

    bool MeshResources::Register(MeshDataHandle handle, const MeshCreateInfo& info)
    {
        if (!info.ExtraVertexData.empty() && info.ExtraVertexData.size() != info.VertexCount)
        {
            NORVES_LOG_WARNING("MeshResources", "拡張の頂点数が一致しないためメッシュを登録できません。vertexCount=%u extraCount=%zu",
                               info.VertexCount, info.ExtraVertexData.size());
            return false;
        }

        // 登録先はインデックスを常に 32 ビット単位で読み取る。
        if (info.IndexType != IndexFormat::UInt32 ||
            (info.IndexDataSize != 0 && info.IndexDataSize < info.IndexCount * sizeof(uint32_t)))
        {
            return false;
        }

        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->Device || !impl->ProceduralMeshes)
        {
            return false;
        }

        // 拡張頂点がなければ、RegisterMesh は最初に同じ ID の行を消すため、
        // 表に残るのはこの呼び出しが入れた行だけになる。
        // 拡張頂点があれば、バッファが揃うまで既存の行を残すため、登録成功後だけ行を外す。
        bool bMayHoldOwnRow = info.ExtraVertexData.empty();
        try
        {
            const bool bRegistered = impl->ProceduralMeshes->RegisterMesh(
                handle, info.VertexData, info.VertexDataSize,
                static_cast<const uint32_t*>(info.IndexData), info.IndexCount,
                info.SubMeshes.data(), static_cast<uint32_t>(info.SubMeshes.size()),
                info.ExtraVertexData.data(), static_cast<uint32_t>(info.ExtraVertexData.size()));
            if (bRegistered)
            {
                bMayHoldOwnRow = true;
                m_pOwner->ChangeLog().Notify(RenderResourceKind::Mesh, handle.Id);
            }
            return bRegistered;
        }
        catch (...)
        {
            if (bMayHoldOwnRow)
            {
                impl->ProceduralMeshes->UnregisterMesh(handle);
            }
            throw;
        }
    }

    const MeshResources::MeshGPUData *MeshResources::GetGPUData(MeshDataHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ProceduralMeshes
                   ? impl->ProceduralMeshes->GetMeshGPUData(handle)
                   : nullptr;
    }

    bool MeshResources::TryGetSubMeshRanges(
        MeshDataHandle handle,
        Container::FixedArray<SubMeshRange, MAX_MATERIAL_SLOTS>& out,
        uint32_t& outCount) const
    {
        outCount = 0;
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ProceduralMeshes
                   ? impl->ProceduralMeshes->TryGetSubMeshRanges(handle, out, outCount)
                   : false;
    }

    bool MeshResources::TryGetLocalBounds(MeshDataHandle handle, BoundingBox &outBounds) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ProceduralMeshes
                   ? impl->ProceduralMeshes->TryGetLocalBounds(handle, outBounds)
                   : false;
    }

    void MeshResources::Unregister(MeshDataHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->ProceduralMeshes)
        {
            impl->ProceduralMeshes->UnregisterMesh(handle);
            m_pOwner->ChangeLog().Notify(RenderResourceKind::Mesh, handle.Id);
        }
    }

    size_t MeshResources::GetCount() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ProceduralMeshes ? impl->ProceduralMeshes->GetMeshCount() : 0;
    }

    ResourceChangeLog *MeshResources::GetChangeLog() const
    {
        return m_pOwner ? &m_pOwner->ChangeLog() : nullptr;
    }

    SkinnedMeshResources::SkinnedMeshResources(RenderResources* pOwner)
        : m_pOwner(pOwner)
    {
    }

    void SkinnedMeshResources::BeginFrame(uint64_t completedSubmissionSerial)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->SkinnedMeshes)
        {
            impl->SkinnedMeshes->BeginFrame(completedSubmissionSerial);
        }
    }

    void SkinnedMeshResources::PreloadFrameLeases(
        const Container::VariableArray<Container::TSharedPtr<const SkinnedMeshFrameLease>>& frameLeases)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->SkinnedMeshes)
        {
            impl->SkinnedMeshes->PreloadFrameLeases(frameLeases);
        }
    }

    bool SkinnedMeshResources::PrepareDraw(
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease,
        const Container::VariableArray<Math::Matrix4x4>& bonePalette,
        const Math::Matrix4x4& worldTransform,
        SkinnedMeshPreparedDraw& outPrepared,
        const Container::VariableArray<Math::Matrix4x4>* previousBonePalette,
        const Math::Matrix4x4* previousWorldTransform)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes
                   ? impl->SkinnedMeshes->PrepareDraw(frameLease, bonePalette, worldTransform, outPrepared,
                                                      previousBonePalette, previousWorldTransform)
                   : false;
    }

    bool SkinnedMeshResources::ResolvePartDraws(
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease,
        const DrawCommand& command,
        const SkinnedLodView& mainView,
        float shadowTexelWorldMeters,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws,
        Container::VariableArray<uint8_t>* outPartLods,
        const SkinnedPartDrawOptions& options)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->SkinnedMeshes)
        {
            outPartDraws.clear();
            if (outPartLods)
            {
                outPartLods->clear();
            }
            return false;
        }
        return impl->SkinnedMeshes->ResolvePartDraws(frameLease, command, mainView, shadowTexelWorldMeters,
                                                    outPartDraws, outPartLods, options);
    }

    bool SkinnedMeshResources::MarkLastUse(
        const SkinnedMeshPreparedDraw& prepared,
        const Container::TSharedPtr<const SkinnedMeshFrameLease>& frameLease)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes
                   ? impl->SkinnedMeshes->MarkLastUse(prepared, frameLease)
                   : false;
    }

    bool SkinnedMeshResources::CommitSubmittedFrame(uint64_t submissionSerial)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes
                   ? impl->SkinnedMeshes->CommitSubmittedFrame(submissionSerial)
                   : false;
    }

    void SkinnedMeshResources::AbortFrame()
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->SkinnedMeshes)
        {
            impl->SkinnedMeshes->AbortFrame();
        }
    }

    bool SkinnedMeshResources::GetLifetimeSnapshot(
        SkinnedMeshHandle handle,
        SkinnedMeshGpuLifetimeSnapshot& outSnapshot) const
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes
                   ? impl->SkinnedMeshes->GetLifetimeSnapshot(handle, outSnapshot)
                   : false;
    }

    bool SkinnedMeshResources::IsResident(SkinnedMeshHandle handle) const
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes && impl->SkinnedMeshes->IsResident(handle);
    }

    bool SkinnedMeshResources::TryGetChunks(SkinnedMeshHandle handle,
                                            Container::VariableArray<MeshIndexChunk>& out) const
    {
        out.clear();
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes && impl->SkinnedMeshes->TryGetChunks(handle, out);
    }

    bool SkinnedMeshResources::TryGetSurfaceSource(SkinnedMeshHandle handle, SkinnedSurfaceGpuSource& out) const
    {
        out = {};
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->SkinnedMeshes && impl->SkinnedMeshes->TryGetSurfaceSource(handle, out);
    }

    void SkinnedMeshResources::SetChunkBuilderForTesting(MeshIndexChunkBuilder builder)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->SkinnedMeshes)
        {
            impl->SkinnedMeshes->SetChunkBuilderForTesting(builder);
        }
    }

    MegaGeometryResources::MegaGeometryResources(RenderResources *pOwner)
        : m_pOwner(pOwner)
    {
    }

    MegaGeometry::MegaMeshHandle MegaGeometryResources::CreateMegaMesh(
        const MegaGeometry::MegaMeshCreateInfo &createInfo)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->MegaGeometryResources)
        {
            return MegaGeometry::MegaMeshHandle::Invalid();
        }

        const MegaGeometry::MegaMeshHandle handle = impl->MegaGeometryResources->CreateMegaMesh(createInfo);
        // ページを2つ以上持つメッシュだけが、子のページを要求する。要求のバッファは最初のそのメッシュで確保する
        // （作れなくても描画は続く。要求を取らないだけ）
        if (handle.IsValid() && impl->GeometryPageFeedback)
        {
            const MegaGeometry::MegaMeshGPUData *gpuData = impl->MegaGeometryResources->GetMegaMeshGPUData(handle);
            if (gpuData && gpuData->PageCount > 1)
            {
                impl->GeometryPageFeedback->SetEnabled(true);
            }
        }
        return handle;
    }

    const MegaGeometry::MegaMeshGPUData *MegaGeometryResources::GetMegaMeshGPUData(
        MegaGeometry::MegaMeshHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources
                   ? impl->MegaGeometryResources->GetMegaMeshGPUData(handle)
                   : nullptr;
    }

    const MegaGeometry::MegaMeshGPUData *MegaGeometryResources::GetReadyMegaMeshGPUData(
        MegaGeometry::MegaMeshHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources
                   ? impl->MegaGeometryResources->GetReadyMegaMeshGPUData(handle)
                   : nullptr;
    }

    bool MegaGeometryResources::HasPendingGpuUploads() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources && impl->MegaGeometryResources->HasPendingGpuUploads();
    }

    void MegaGeometryResources::ReleaseMegaMesh(MegaGeometry::MegaMeshHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->MegaGeometryResources)
        {
            impl->MegaGeometryResources->ReleaseMegaMesh(handle);
        }
    }

    bool MegaGeometryResources::CopyPageTableIfChanged(
        uint64_t &inOutVersion, Container::VariableArray<MegaGeometry::GeometryPageTable::Entry> &out) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources &&
               impl->MegaGeometryResources->CopyPageTableIfChanged(inOutVersion, out);
    }

    bool MegaGeometryResources::ResolvePageTableIndex(uint32_t globalIndex, uint64_t tableVersion, uint64_t &outMeshId,
                                                      uint32_t &outPageId) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources &&
               impl->MegaGeometryResources->ResolvePageTableIndex(globalIndex, tableVersion, outMeshId, outPageId);
    }

    bool MegaGeometryResources::SetMegaMeshPageRegion(MegaGeometry::MegaMeshHandle handle, uint32_t pageId,
                                                      uint32_t region)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources &&
               impl->MegaGeometryResources->SetMegaMeshPageRegion(handle, pageId, region);
    }

    RHI::BufferPtr MegaGeometryResources::GetCurrentPageRequestBuffer() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GeometryPageFeedback ? impl->GeometryPageFeedback->GetCurrentBuffer() : RHI::BufferPtr{};
    }

    uint32_t MegaGeometryResources::GetCurrentPageRequestCapacity() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GeometryPageFeedback ? impl->GeometryPageFeedback->GetCurrentCapacity() : 0u;
    }

    void MegaGeometryResources::SetCurrentPageTableVersion(uint64_t tableVersion)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->GeometryPageFeedback)
        {
            impl->GeometryPageFeedback->SetCurrentTableVersion(tableVersion);
        }
    }

    bool MegaGeometryResources::RecordPageRequestHostBarrier(RHI::ICommandList &commandList)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GeometryPageFeedback && impl->GeometryPageFeedback->RecordHostReadBarrier(commandList);
    }

    void MegaGeometryResources::SetPageStreamingEnabled(bool bEnabled)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->MegaGeometryResources)
        {
            impl->MegaGeometryResources->SetPageStreamingEnabled(bEnabled);
        }
    }

    bool MegaGeometryResources::IsPageStreamingEnabled() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources && impl->MegaGeometryResources->IsPageStreamingEnabled();
    }

    bool MegaGeometryResources::HasPendingPageStreaming() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GeometryPageStreaming && impl->GeometryPageStreaming->HasPendingWork();
    }

    bool MegaGeometryResources::GetPageStreamingSnapshot(GeometryPageStreamingSnapshot &out) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->GeometryPageStreaming)
        {
            return false;
        }
        const GeometryPageStreamerStats stats = impl->GeometryPageStreaming->GetStats();
        out.WantedPages = stats.WantedPages;
        out.ReadingPages = stats.ReadingPages;
        out.ReadyPages = stats.ReadyPages;
        out.UploadingPages = stats.UploadingPages;
        out.ResidentPages = stats.ResidentPages;
        out.ResidentBytes = stats.ResidentBytes;
        out.EvictedPages = stats.EvictedPages;
        out.PagesUploaded = stats.PagesUploaded;
        out.BudgetBlockedFrames = stats.BudgetBlockedFrames;
        impl->GeometryPageStreaming->GetResidentBudget(out.bBudgetLimited, out.BudgetBytes);
        impl->GeometryPageStreaming->GetLevelCounts(out.ResidentPagesPerLevel, out.PendingPagesPerLevel);
        out.FixedBytes = impl->MegaGeometryResources ? impl->MegaGeometryResources->GetMeshRegionBytes() : 0;
        if (impl->GeometryBuffers)
        {
            const GeometryPoolStats pool = impl->GeometryBuffers->GetStats();
            out.PoolUsedBytes = pool.UsedBytes;
            out.PoolCapacityBytes = pool.CapacityBytes;
        }
        out.RequestOverflowTotal = impl->GeometryPageFeedback ? impl->GeometryPageFeedback->GetStats().OverflowTotal : 0;
        return true;
    }

    bool MegaGeometryResources::TakePageRequests(MegaGeometry::GeometryPageRequestSet &out)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->GeometryPageFeedback && impl->GeometryPageFeedback->TakeRequests(out);
    }

    ModelHandle MegaGeometryResources::RegisterModel(MegaGeometry::MegaMeshHandle megaMeshHandle,
                                                     const Container::String &debugName,
                                                     const Container::String &sourcePath)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources
                   ? impl->MegaGeometryResources->RegisterModel(megaMeshHandle, debugName, sourcePath)
                   : ModelHandle::Invalid();
    }

    ModelHandle MegaGeometryResources::LoadModel(
        const Asset::AssetSystem& assetSystem,
        const Container::String& logicalPath)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->bInitialized || !impl->MegaGeometryResources || !m_pOwner)
        {
            return ModelHandle::Invalid();
        }

        return ResourceIO::LoadCookedModel(
            assetSystem,
            logicalPath,
            ModelLoadResourceContext{m_pOwner->Textures(), *this});
    }

    bool MegaGeometryResources::SetModelAssetSystem(
        Container::TSharedPtr<const Asset::AssetSystem> assetSystem)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ModelAssets
                   ? impl->ModelAssets->SetAssetSystem(std::move(assetSystem))
                   : false;
    }

    Container::TSharedPtr<const Asset::AssetSystem> MegaGeometryResources::GetModelAssetSystem() const
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ModelAssets ? impl->ModelAssets->GetAssetSystem() : nullptr;
    }

    uint32_t MegaGeometryResources::LoadModelAsync(
        const Container::String& logicalPath,
        Delegate<void, ModelHandle> callback)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ModelAssets
                   ? impl->ModelAssets->LoadModelAsync(logicalPath, std::move(callback))
                   : 0;
    }

    uint32_t MegaGeometryResources::FlushCompletedModelLoads(uint32_t maxLoadsPerFrame)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ModelAssets
                   ? impl->ModelAssets->FlushCompletedModelLoads(maxLoadsPerFrame)
                   : 0;
    }

    void MegaGeometryResources::CancelModelLoad(uint32_t requestId)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->ModelAssets)
        {
            impl->ModelAssets->CancelModelLoad(requestId);
        }
    }

    bool MegaGeometryResources::CancelPendingModelLoadsAndWait()
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ModelAssets
                   ? impl->ModelAssets->CancelPendingModelLoadsAndWait()
                   : false;
    }

    uint32_t MegaGeometryResources::GetPendingAsyncModelLoadCount() const
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->ModelAssets
                   ? impl->ModelAssets->GetPendingAsyncModelLoadCount()
                   : 0;
    }

    MegaGeometry::MegaMeshHandle MegaGeometryResources::GetModelMegaMeshHandle(ModelHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources
                   ? impl->MegaGeometryResources->GetModelMegaMeshHandle(handle)
                   : MegaGeometry::MegaMeshHandle::Invalid();
    }

    Container::String MegaGeometryResources::GetModelSourcePath(ModelHandle handle) const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources
                   ? impl->MegaGeometryResources->GetModelSourcePath(handle)
                   : Container::String{};
    }

    size_t MegaGeometryResources::GetModelCount() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources ? impl->MegaGeometryResources->GetModelCount() : 0;
    }

    uint32_t MegaGeometryResources::GetGBufferProgramMeshCount() const
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        return impl && impl->MegaGeometryResources ? impl->MegaGeometryResources->GetGBufferProgramMeshCount() : 0;
    }

    void MegaGeometryResources::ReleaseModel(ModelHandle handle)
    {
        auto *impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (!impl || !impl->MegaGeometryResources)
        {
            return;
        }

        if (!impl->ModelAssets || !impl->ModelAssets->IsBound())
        {
            ReleaseModelUnmanaged(handle);
            return;
        }

        ResourceIO::ModelCacheReleaseResult released = impl->ModelAssets->ReleaseManagedModel(handle);
        if (!released.bManaged)
        {
            ReleaseModelUnmanaged(handle);
        }
        else if (released.HandleToRelease.IsValid())
        {
            ReleaseModelUnmanaged(released.HandleToRelease);
        }
        else if (released.bLastCurrentLeaseReleased)
        {
            // 材質を読み終えるまで、世代の切り替えや一括消去でモデルが消えないようにする。
            impl->ModelAssets->DetachUnusedModelIf(handle, [this, impl, handle]()
            {
                const auto *data = GetMegaMeshGPUData(GetModelMegaMeshHandle(handle));
                if (!data)
                {
                    return false;
                }

                const auto &material = data->Material;
                const TextureHandle textures[] = {
                    material.AlbedoTexture, material.NormalTexture, material.MetallicTexture, material.RoughnessTexture,
                    material.AOTexture, material.ORMTexture, material.HeightTexture, material.EmissiveTexture};
                for (const auto texture : textures)
                {
                    uint32_t index = 0;
                    if (texture.IsValid() && m_pOwner->Textures().TryGetVirtualTextureIndex(texture, index))
                    {
                        impl->QueueRelease({.Model = handle});
                        return true;
                    }
                }
                return false;
            });
        }
    }

    void MegaGeometryResources::ReleaseModelUnmanaged(ModelHandle handle)
    {
        auto* impl = m_pOwner ? m_pOwner->m_Impl.get() : nullptr;
        if (impl && impl->MegaGeometryResources)
        {
            impl->MegaGeometryResources->ReleaseModel(handle);
        }
    }

    RenderResources::RenderResources()
        : m_Impl(Container::MakeUnique<Impl>()),
          m_Gpu(this),
          m_Textures(this),
          m_SkinnedMeshes(this),
          m_Materials(this),
          m_Meshes(this),
          m_MegaGeometry(this)
    {
    }

    RenderResources::~RenderResources()
    {
        Shutdown();
    }

    bool RenderResources::Initialize(Container::TSharedPtr<RHI::IDevice> device)
    {
        if (m_Impl->bInitialized)
        {
            return true;
        }

        m_Impl->bShuttingDown = false;
        m_Impl->Device = std::move(device);
        if (!m_Impl->Device)
        {
            NORVES_LOG_ERROR("RenderResources", "Device is null");
            return false;
        }

        m_Impl->GpuResources = Container::MakeUnique<GpuResourceStore>(m_Impl->Device, m_Impl->NextHandleId);
        m_Impl->GpuResources->SetRetireQueue(&m_Impl->RetireQueue);
        m_Impl->MaterialLifetime = Container::MakeShared<MaterialTextureLifetime>();
        m_Impl->MaterialLifetime->Textures = &m_Textures;
        m_Impl->AnonymousTextureLifetime = Container::MakeShared<TextureRegistrationLifetime>();
        m_Impl->AnonymousTextureLifetime->Store = m_Impl->GpuResources.get();
        // ステージングのリング。VT
        // のタイルとジオメトリの区画の両方が使うので、sparse
        // の対応に関わらず作る（リングのバッファは最初の書き込みまで作らない）
        m_Impl->TileUpload = Container::MakeUnique<TileUploader>(m_Impl->Device);
        {
            const RHI::SparseCapabilities &sparse = m_Impl->Device->GetCapabilities().Sparse;
            if (sparse.bSparseBinding && sparse.bResidencyImage2D)
            {
                m_Impl->SparsePool = Container::MakeUnique<SparsePagePool>(m_Impl->Device);
                m_Impl->VtFeedback = Container::MakeUnique<VirtualTextureFeedbackRing>(m_Impl->Device);
                m_Impl->VtGpu = Container::MakeUnique<DeviceVirtualTextureGpu>(m_Impl->Device, *m_Impl->TileUpload);
                m_Impl->VtStreamer = Container::MakeUnique<VirtualTextureStreamer>(
                    *m_Impl->SparsePool, *m_Impl->VtGpu, &m_Impl->RetireQueue);
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        // 比較の撮影（Game の --wasteland-finest-lod）は見える地形を全部最も細かい段で描き、1 つのメッシュのページだけで
        // 1 GB の塊を超える。ページはメッシュと同じ塊にしか置けないので、環境変数 NORVES_GEOMETRY_POOL_BLOCK_MB（64〜4095）で
        // 塊を大きくし、全部のメッシュのページが 1 つの塊の置き場を分け合えるようにする（開発ビルドだけ。
        // storage buffer の 1 つの束縛の上限 maxStorageBufferRange を超えない大きさに抑える）
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
            const char *blockText = std::getenv("NORVES_GEOMETRY_POOL_BLOCK_MB");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
            if (blockText != nullptr && blockText[0] != '\0')
            {
                char *end = nullptr;
                const unsigned long blockMb = std::strtoul(blockText, &end, 10);
                if (end != blockText && *end == '\0' && blockMb >= 64ul && blockMb <= 4095ul)
                {
                    constexpr uint64_t BytesPerMb = 1024ull * 1024ull;
                    uint64_t blockBytes = static_cast<uint64_t>(blockMb) * BytesPerMb;
                    const uint64_t maxRange = m_Impl->Device ? m_Impl->Device->GetCapabilities().MaxStorageBufferRange : 0;
                    if (maxRange != 0 && blockBytes > maxRange)
                    {
                        blockBytes = maxRange / BytesPerMb * BytesPerMb;
                    }
                    m_Impl->GeometryPoolBlockBytes = blockBytes;
                    LOG_INFO_F("GEOMETRY_POOL_BLOCK block_mb=%llu requested_mb=%lu max_storage_buffer_range=%llu source=env",
                               static_cast<unsigned long long>(blockBytes / BytesPerMb), blockMb,
                               static_cast<unsigned long long>(maxRange));
                }
            }
        }
#endif
        // 塊は 1 つの storage buffer として束縛するので、既定の大きさも maxStorageBufferRange（MB 単位に切り下げ）に抑える
        {
            constexpr uint64_t BytesPerMb = 1024ull * 1024ull;
            const uint64_t maxRange = m_Impl->Device ? m_Impl->Device->GetCapabilities().MaxStorageBufferRange : 0;
            if (maxRange != 0 && m_Impl->GeometryPoolBlockBytes > maxRange)
            {
                m_Impl->GeometryPoolBlockBytes = maxRange / BytesPerMb * BytesPerMb;
            }
        }
        m_Impl->GeometryBuffers = Container::MakeUnique<GeometryPool>(m_Impl->Device, m_Impl->GeometryPoolBlockBytes);
        m_Impl->SkinnedMeshes = Container::MakeUnique<SkinnedMeshGpuStore>(m_Impl->Device);
        m_Impl->MegaGeometryResources = Container::MakeUnique<MegaGeometryResourceStore>(
            m_Impl->Device, m_Impl->NextHandleId, m_Impl->GeometryBuffers.get(), m_Impl->TileUpload.get(),
            &m_Impl->RetireQueue);
        // ページの要求のバッファ。バッファは、ページを2つ以上持つメッシュを作るまで確保しない（CreateMegaMesh が有効にする）
        GeometryPageRequestRing::Config pageRequestConfig;
#if NORVES_BUILD_DEVELOPMENT
        // 比較の撮影（Game の --wasteland-finest-lod）は見える地形を全部最も細かい段で描き、1 フレームに使うページが
        // 既定の容量を超える。溢れた使用の印は LRU に届かず、描いているページが古く見えて追い出されるので、
        // 環境変数 NORVES_GEOMETRY_PAGE_REQUEST_CAPACITY（既定の容量〜1048576）で 1 枚の要求の件数を広げる（開発ビルドだけ）
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
            const char *capacityText = std::getenv("NORVES_GEOMETRY_PAGE_REQUEST_CAPACITY");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
            if (capacityText != nullptr && capacityText[0] != '\0')
            {
                char *end = nullptr;
                const unsigned long capacity = std::strtoul(capacityText, &end, 10);
                if (end != capacityText && *end == '\0' &&
                    capacity >= MegaGeometry::GeometryPageRequestBuffer::DefaultCapacity && capacity <= 1048576ul)
                {
                    pageRequestConfig.Capacity = static_cast<uint32_t>(capacity);
                    LOG_INFO_F("GEOMETRY_PAGE_REQUEST_CAPACITY capacity=%lu source=env", capacity);
                }
            }
        }
#endif
        m_Impl->GeometryPageFeedback = Container::MakeUnique<GeometryPageRequestRing>(m_Impl->Device, pageRequestConfig);
        // ページを持つメッシュの、読み込み・書き込み・追い出し。窓口はストア（ストアより先に手放す）
        m_Impl->GeometryPageStreaming = Container::MakeUnique<GeometryPageStreamer>(*m_Impl->MegaGeometryResources);
        // 予算の取り分: ジオメトリは VT に比べて小さい（根のページと、要求されたページだけ）ので、VT : ジオメトリ = 3 : 1 にする。
        // ジオメトリの目標は、読み込んだメッシュの作業集合の求め（PollVideoMemoryBudget）に届かなければ求めまで上がる。
        // 上限が無いときは目標を持たない（外さない）
        m_Impl->VideoMemoryBudget.SetPoolShare(VideoMemoryPool::VirtualTexture, 3);
        m_Impl->VideoMemoryBudget.SetPoolShare(VideoMemoryPool::Geometry, 1);
#if NORVES_BUILD_DEVELOPMENT
        // 比較の撮影（Game の --wasteland-finest-lod）は見える地形を全部最も細かい段で描くので、ジオメトリの取り分を
        // 環境変数 NORVES_VRAM_GEOMETRY_SHARE（1〜65535。VT は 3 のまま）で大きくする（開発ビルドだけ）
        {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
            const char *shareText = std::getenv("NORVES_VRAM_GEOMETRY_SHARE");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
            if (shareText != nullptr && shareText[0] != '\0')
            {
                char *end = nullptr;
                const unsigned long share = std::strtoul(shareText, &end, 10);
                if (end != shareText && *end == '\0' && share >= 1ul && share <= VideoMemoryBudgetManager::MaxShareWeight)
                {
                    m_Impl->VideoMemoryBudget.SetPoolShare(VideoMemoryPool::Geometry, static_cast<uint32_t>(share));
                    LOG_INFO_F("VRAM_POOL_SHARE geometry=%lu virtual_texture=3 source=env", share);
                }
            }
        }
#endif
        m_Impl->ProceduralMeshes = Container::MakeUnique<ProceduralMeshGpuStore>(m_Impl->Device);
        if (m_Impl->TextureAssets)
        {
            m_Impl->TextureAssets->Bind(m_Impl->Device.get(), m_Impl->GpuResources.get());
        }

        m_Impl->bInitialized = true;
        if (m_Impl->ModelAssets)
        {
            m_Impl->ModelAssets->Bind(&m_Textures, &m_MegaGeometry);
        }
        LOG_INFO("RenderResources initialized");
        return true;
    }

    void RenderResources::Shutdown()
    {
        if (!m_Impl->bInitialized)
        {
            return;
        }

        m_Impl->bShuttingDown = true;
        CloseAsyncAssetLoadAdmissionAndWait();
        ClearAllResources();
        if (m_Impl->Device)
        {
            m_Impl->Device->WaitIdle();
        }
        // GPU が止まったので、ストリーマが持つページを RetireQueue へ渡して手放し、待っていた RHI 資源を期限を問わず全部破棄する。
        m_Impl->GeometryPageStreaming.reset();
        m_Impl->VtStreamer.reset();
        m_Impl->VtTilesBound = 0;
        m_Impl->VtGpu.reset();
        m_Impl->VtIndexByTexture.clear();
        m_Impl->VtPendingReady.clear();
        m_Impl->RetireQueue.Clear();
        m_Impl->TileUpload.reset();
        m_Impl->VtFeedback.reset();
        m_Impl->GeometryPageFeedback.reset();
        m_Impl->SparsePool.reset();
        m_Impl->GeometryBuffers.reset();
        if (m_Impl->SkinnedMeshes)
        {
            m_Impl->SkinnedMeshes->ForceClearAfterWaitIdle();
        }
        if (m_Impl->ModelAssets)
        {
            m_Impl->ModelAssets->Unbind();
        }
        if (m_Impl->TextureAssets)
        {
            m_Impl->TextureAssets->Unbind();
        }
        m_Impl->SkinnedMeshes.reset();

        m_Impl->ProceduralMeshes.reset();
        m_Impl->MegaGeometryResources.reset();
        if (m_Impl->AnonymousTextureLifetime)
        {
            Thread::ScopedLock lock(m_Impl->AnonymousTextureLifetime->Mutex);
            m_Impl->AnonymousTextureLifetime->Store = nullptr;
        }
        m_Impl->AnonymousTextureLifetime.reset();
        m_Impl->GpuResources.reset();
        m_Impl->Device.reset();
        m_Impl->bInitialized = false;
        m_Impl->bShuttingDown = false;
        LOG_INFO("RenderResources shutdown");
    }

    bool RenderResources::IsInitialized() const
    {
        return m_Impl->bInitialized;
    }

    void RenderResources::BeginRetireFrame(uint64_t completedSubmissionSerial)
    {
        m_Impl->RetireQueue.BeginFrame(completedSubmissionSerial);

        // 解放要求時に残る最大 FRAME_PACKET_BUFFER_COUNT 枚に加え、古いハンドルを含むパケットがもう 1 枚届き得る。
        // その最後の 1 枚を描き終えた次のフレームで登録を外す。
        constexpr uint64_t ReleaseDelayFrames = FRAME_PACKET_BUFFER_COUNT + 2;
        Container::VariableArray<Impl::PendingRelease> readyToRelease;
        {
            Thread::ScopedLock lock(m_Impl->PendingReleaseMutex);
            const uint64_t frame = ++m_Impl->RetireFrameCount;
            auto &pending = m_Impl->PendingReleases;
            while (!pending.empty() && frame - pending.front().RequestedAtFrame >= ReleaseDelayFrames)
            {
                readyToRelease.push_back(pending.front());
                pending.pop_front();
            }
        }
        for (const auto &release : readyToRelease)
        {
            if (release.Model.IsValid())
            {
                m_Impl->MegaGeometryResources->ReleaseModel(release.Model);
            }
            else
            {
                m_Impl->GpuResources->ReleaseTexture(release.Texture);
            }
        }

        if (m_Impl->TileUpload)
        {
            m_Impl->TileUpload->BeginFrame(completedSubmissionSerial);
        }
        if (m_Impl->VtFeedback)
        {
            m_Impl->VtFeedback->BeginFrame(completedSubmissionSerial);
        }
        if (m_Impl->GeometryPageFeedback)
        {
            m_Impl->GeometryPageFeedback->BeginFrame(completedSubmissionSerial);
        }
        // 期限の来たページがプールへ戻った後の使用量を、変わっていれば台帳へ出す
        if (m_Impl->SparsePool)
        {
            m_Impl->SparsePool->LogLedgerIfChanged();
        }
        if (m_Impl->GeometryBuffers)
        {
            m_Impl->GeometryBuffers->LogLedgerIfChanged();
        }
    }

    void RenderResources::CommitRetireFrame(uint64_t submissionSerial)
    {
        m_Impl->RetireQueue.CommitFrame(submissionSerial);
        if (m_Impl->TileUpload)
        {
            m_Impl->TileUpload->CommitFrame(submissionSerial);
        }
        if (m_Impl->VtFeedback)
        {
            m_Impl->VtFeedback->CommitFrame(submissionSerial);
        }
        if (m_Impl->GeometryPageFeedback)
        {
            m_Impl->GeometryPageFeedback->CommitFrame(submissionSerial);
        }
    }

    void RenderResources::AbortRetireFrame()
    {
        m_Impl->RetireQueue.AbortFrame();
        if (m_Impl->TileUpload)
        {
            m_Impl->TileUpload->AbortFrame();
        }
        if (m_Impl->VtFeedback)
        {
            m_Impl->VtFeedback->AbortFrame();
        }
        if (m_Impl->GeometryPageFeedback)
        {
            m_Impl->GeometryPageFeedback->AbortFrame();
        }
    }

    uint32_t RenderResources::RecordTileUploads(RHI::ICommandList &commandList)
    {
        // 書き込み待ちのジオメトリを、リングの空きとこのフレームの上限の範囲で積んでから、まとめて記録する
        if (m_Impl->MegaGeometryResources)
        {
            m_Impl->MegaGeometryResources->PumpUploads(MegaGeometryUploadBytesPerFrame);
        }
        return m_Impl->TileUpload ? m_Impl->TileUpload->RecordCopies(commandList) : 0u;
    }

    TileUploader *RenderResources::GetTileUploader() const
    {
        return m_Impl->TileUpload.get();
    }

    VirtualTextureFeedbackRing *RenderResources::GetVirtualTextureFeedback() const
    {
        return m_Impl->VtFeedback.get();
    }

    bool RenderResources::TakeVirtualTextureRequests(VirtualTextureRequestSet &out)
    {
        return m_Impl->VtFeedback ? m_Impl->VtFeedback->TakeRequests(out) : false;
    }

    void RenderResources::RecordVirtualTextureFeedbackBarrier(RHI::ICommandList &commandList)
    {
        if (m_Impl->VtFeedback)
        {
            m_Impl->VtFeedback->RecordHostReadBarrier(commandList);
        }
    }

    VirtualTextureStreamer *RenderResources::GetVirtualTextureStreamer() const
    {
        return m_Impl->VtStreamer.get();
    }

    void RenderResources::UpdateVirtualTextureStreaming()
    {
        Impl &impl = *m_Impl;
        if (!impl.VtStreamer)
        {
            return;
        }
        {
            Thread::ScopedLock lock(impl.VtMutex);
            if (impl.VtIndexByTexture.empty())
            {
                return;
            }
        }

        VirtualTextureRequestSet requests;
        const bool bHasRequests = TakeVirtualTextureRequests(requests);
        ++impl.VtFrame;
        impl.VtTilesBound += impl.VtStreamer->Update(impl.VtFrame, bHasRequests ? &requests : nullptr).TilesBound;

        // 常駐するタイルの数が変わったときだけ、約1秒（60フレーム）に1回までログへ出す
        constexpr uint64_t LogIntervalFrames = 60;
        if (impl.VtFrame - impl.VtLoggedFrame >= LogIntervalFrames)
        {
            const VirtualTextureStreamerStats stats = impl.VtStreamer->GetStats();
            if (stats.ResidentTiles != impl.VtLoggedResident)
            {
                LOG_INFO("VT_STREAMER textures=%u resident=%u reading=%u ready=%u "
                         "wanted=%u failed=%u bind_failures=%llu",
                         static_cast<unsigned>(stats.TextureCount), static_cast<unsigned>(stats.ResidentTiles),
                         static_cast<unsigned>(stats.ReadingTiles), static_cast<unsigned>(stats.ReadyTiles),
                         static_cast<unsigned>(stats.WantedTiles), static_cast<unsigned>(stats.FailedTiles),
                         static_cast<unsigned long long>(stats.BindFailures));
                impl.VtLoggedResident = stats.ResidentTiles;
            }
            impl.VtLoggedFrame = impl.VtFrame;
        }
    }

    void RenderResources::UpdateGeometryPageStreaming()
    {
        Impl &impl = *m_Impl;
        if (!impl.bInitialized || !impl.GeometryPageStreaming || !impl.GeometryPageFeedback)
        {
            return;
        }

        MegaGeometry::GeometryPageRequestSet requests;
        const bool bHasRequests = impl.GeometryPageFeedback->TakeRequests(requests);
        // 要求の LastRequestedFrame と同じ時計（要求のリングのフレーム）で進める。要求の新旧が取り込んだ Update に依らず保たれる
        impl.GeometryPageFrame = std::max(impl.GeometryPageFrame, impl.GeometryPageFeedback->GetFrameCounter());
        impl.GeometryPageStreaming->Update(impl.GeometryPageFrame, bHasRequests ? &requests : nullptr);

        // 常駐・進行中の各段・追い出しの数のどれかが変わったときだけ、約1秒（60フレーム）に1回までログへ出す。
        // 読み込みが落ち着いたとき（待ちが無くなった）は、間隔を待たずに出す（撮影の検査が、撮った時点の数を最後の行で読む）
        constexpr uint64_t LogIntervalFrames = 60;
        const bool bLogDue = impl.GeometryPageFrame - impl.GeometryPageLoggedFrame >= LogIntervalFrames;
        if (bLogDue || !impl.GeometryPageStreaming->HasPendingWork())
        {
            const GeometryPageStreamerStats stats = impl.GeometryPageStreaming->GetStats();
            const GeometryPageStreamerStats &logged = impl.GeometryPageLoggedStats;
            if (!impl.bGeometryPageLogged || stats.ResidentPages != logged.ResidentPages ||
                stats.UploadingPages != logged.UploadingPages || stats.ReadyPages != logged.ReadyPages ||
                stats.ReadingPages != logged.ReadingPages || stats.WantedPages != logged.WantedPages ||
                stats.EvictedPages != logged.EvictedPages)
            {
                constexpr double BytesPerMb = 1024.0 * 1024.0;
                // 要求の列の溢れ（容量を超えて捨てた要求と使用の印の延べ件数）。溢れた使用の印は LRU に届かない
                const GeometryPageRequestRing::Stats requestStats = impl.GeometryPageFeedback->GetStats();
                LOG_INFO("GEOMETRY_PAGES resident=%u uploading=%u ready=%u "
                         "reading=%u wanted=%u failed=%u "
                         "resident_mb=%.2f evicted=%llu budget_blocked=%llu "
                         "parent_wait=%llu upload_blocked=%llu request_overflow=%llu request_capacity=%u request_peak=%u",
                         static_cast<unsigned>(stats.ResidentPages), static_cast<unsigned>(stats.UploadingPages),
                         static_cast<unsigned>(stats.ReadyPages), static_cast<unsigned>(stats.ReadingPages),
                         static_cast<unsigned>(stats.WantedPages), static_cast<unsigned>(stats.FailedPages),
                         static_cast<double>(stats.ResidentBytes) / BytesPerMb,
                         static_cast<unsigned long long>(stats.EvictedPages),
                         static_cast<unsigned long long>(stats.BudgetBlockedFrames),
                         static_cast<unsigned long long>(stats.ParentWaitSkips),
                         static_cast<unsigned long long>(stats.UploadBlockedFrames),
                         static_cast<unsigned long long>(requestStats.OverflowTotal),
                         static_cast<unsigned>(requestStats.Capacity),
                         static_cast<unsigned>(requestStats.PeakRequests));
                impl.GeometryPageLoggedStats = stats;
                impl.bGeometryPageLogged = true;
            }
            impl.GeometryPageLoggedFrame = impl.GeometryPageFrame;
        }
    }

    SparsePagePool *RenderResources::GetSparsePagePool() const
    {
        return m_Impl->SparsePool.get();
    }

    GeometryPool *RenderResources::GetGeometryPool() const
    {
        return m_Impl->GeometryBuffers.get();
    }

    void RenderResources::SetGeometryPoolBlockBytes(uint64_t blockBytes)
    {
        m_Impl->GeometryPoolBlockBytes = blockBytes;
    }

    size_t RenderResources::GetPendingRetireCount() const
    {
        return m_Impl->RetireQueue.GetPendingCount();
    }

    void RenderResources::SetVideoMemoryCapMb(uint64_t capMb)
    {
        m_Impl->VideoMemoryCapMb = capMb;
    }

    uint64_t RenderResources::GetVideoMemoryCapMb() const
    {
        return m_Impl->VideoMemoryCapMb;
    }

    void RenderResources::PollVideoMemoryBudget()
    {
        Impl* impl = m_Impl.get();
        if (!impl || !impl->bInitialized || !impl->Device)
        {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (!impl->VideoMemoryLogGate.IsPollDue(now))
        {
            return;
        }
        impl->VideoMemoryLogGate.MarkPolled(now);

        const RHI::VideoMemoryBudget budget = impl->Device->GetVideoMemoryBudget();
        const uint64_t budgetBytes = budget.bValid ? budget.BudgetBytes : 0;
        const uint64_t usageBytes = budget.bValid ? budget.UsageBytes : 0;

        constexpr uint64_t kBytesPerMb = 1024ull * 1024ull;

        // 前回ログした値からの変化が 1% 未満なら出さない（初回は必ず出す）。
        if (impl->VideoMemoryLogGate.CommitIfChanged(budgetBytes, usageBytes))
        {
            if (impl->VideoMemoryCapMb > 0)
            {
                NORVES_LOG_INFO("RenderResources",
                                "VRAM_BUDGET heap_budget_mb=%llu heap_usage_mb=%llu cap_mb=%llu "
                                "source=%s",
                    static_cast<unsigned long long>(budgetBytes / kBytesPerMb),
                    static_cast<unsigned long long>(usageBytes / kBytesPerMb),
                    static_cast<unsigned long long>(impl->VideoMemoryCapMb),
                    budget.bValid ? "ext" : "none");
            }
            else
            {
                NORVES_LOG_INFO("RenderResources",
                                "VRAM_BUDGET heap_budget_mb=%llu heap_usage_mb=%llu cap_mb=none "
                                "source=%s",
                    static_cast<unsigned long long>(budgetBytes / kBytesPerMb),
                    static_cast<unsigned long long>(usageBytes / kBytesPerMb),
                    budget.bValid ? "ext" : "none");
            }
        }

        // 予算をプールへ割り振る。ヒープの使用量が取れないときは、台帳が解放待ちの資源とパスが直接作るテクスチャを
        // 数えないので、上限の一定割合をプール以外へ見込む（VideoMemoryBudgetManager::Compute）。
        VideoMemoryBudgetInput input;
        input.bHeapValid = budget.bValid;
        input.HeapBudgetBytes = budget.BudgetBytes;
        input.HeapUsageBytes = budget.UsageBytes;
        input.CapBytes = impl->VideoMemoryCapMb * kBytesPerMb;
        input.DeviceLocalHeapBytes = budget.DeviceLocalHeapBytes;
        if (impl->SparsePool)
        {
            // 貸し出し量ではなく、プールの塊として確保した量を渡す（ヒープの使用量にはその全部が入っている）
            const SparsePagePool::Stats pool = impl->SparsePool->GetStats();
            input.PoolCapacityBytes[static_cast<uint32_t>(VideoMemoryPool::VirtualTexture)] = pool.CapacityBytes;
        }
        if (impl->GeometryBuffers)
        {
            // ジオメトリのプールの塊も、ヒープの使用量に全部入っているので、プール以外から引くために渡す
            input.PoolCapacityBytes[static_cast<uint32_t>(VideoMemoryPool::Geometry)] =
                impl->GeometryBuffers->GetStats().CapacityBytes;
        }

        // VSM の物理ページのプールも、ヒープの使用量に全部入っているので、プール以外から引くために渡す
        input.PoolCapacityBytes[static_cast<uint32_t>(VideoMemoryPool::ShadowMap)] =
            impl->ShadowMapPoolBytes.Load(std::memory_order_acquire);

        // ジオメトリの枠の作業集合の求め: 読み込んだメッシュの区画とページの置き場の見込みの合計に、読み込み中のメッシュが
        // 塊を 1 つ丸ごと足せる余裕を加える。ページはメッシュと同じ塊にしか置けないので、取り分の目標で新しい塊が切り詰められると、
        // 見込みを残せないメッシュのページが置き場を取り合って追い出しと読み直しが止まらない（荒野の 1920×1080 で作業集合の 8 割）
        if (impl->MegaGeometryResources && impl->GeometryBuffers)
        {
            const uint64_t committedBytes = impl->MegaGeometryResources->GetCommittedBytes();
            impl->VideoMemoryBudget.SetPoolDemand(VideoMemoryPool::Geometry,
                                                  committedBytes > 0 ? committedBytes + impl->GeometryPoolBlockBytes : 0);
        }

        const VideoMemoryBudgetResult result = impl->VideoMemoryBudget.Compute(input);
        impl->VideoMemoryBudgetLast = result;

        // ジオメトリの枠の目標を、プールの台帳へ出す（取り分の決め方と、目標に合わせた確保・追い出しは後の段）。
        if (impl->GeometryBuffers)
        {
            impl->GeometryBuffers->SetBudgetTarget(result.bLimited, result.GetTargetBytes(VideoMemoryPool::Geometry));
        }
        // ページのストリーマの目標: 枠から、外せないメッシュの区画（根のページなど）を引いた残りがページの取り分。
        // 目標を超えたぶんは、ストリーマが次の Update で最後に要求されたフレームが古いページから外す。
        if (impl->GeometryPageStreaming && impl->MegaGeometryResources)
        {
            const uint64_t geometryTarget = result.GetTargetBytes(VideoMemoryPool::Geometry);
            const uint64_t fixedBytes = impl->MegaGeometryResources->GetMeshRegionBytes();
            impl->GeometryPageStreaming->SetResidentBudget(result.bLimited,
                                                           geometryTarget > fixedBytes ? geometryTarget - fixedBytes : 0);
        }

        // VT のプールの上限へ反映する。プールの 0 は「上限なし」なので、割り振りが 0 のときは 1 バイトで塞ぐ。
        if (impl->SparsePool)
        {
            const uint64_t vtTarget = result.GetTargetBytes(VideoMemoryPool::VirtualTexture);
            impl->SparsePool->SetCapacityLimitBytes(result.bLimited ? (vtTarget > 0 ? vtTarget : 1) : 0);

            // ストリーマの常駐の目標も同じ値にする。プールは塊の単位でしか増えないので、実際に持てる量を超えない。
            // 目標を超えたぶんは、ストリーマが次の Update で外す。
            if (impl->VtStreamer)
            {
                const uint64_t reachable = impl->SparsePool->GetReachableCapacityBytes();
                impl->VtStreamer->SetResidentBudget(result.bLimited, vtTarget < reachable ? vtTarget : reachable);
            }
        }

        // 予算の割り振りが変わったとき、VT が新しくタイルを外したとき、VT の使用量（MB）が変わったときに VRAM_POOLS を出す
        // （使用量の変化も出すのは、撮影が VT の常駐量の最大を測るため）
        const uint64_t vtUsedBytes = impl->SparsePool ? impl->SparsePool->GetStats().UsedBytes : 0;
        const uint64_t vtUsedMb = vtUsedBytes / kBytesPerMb;
        const uint64_t evictedTiles = impl->VtStreamer ? impl->VtStreamer->GetStats().EvictedTiles : 0;
        const uint64_t evictedPages = impl->GeometryPageStreaming ? impl->GeometryPageStreaming->GetStats().EvictedPages : 0;
        const uint64_t shadowMapPoolMb = input.PoolCapacityBytes[static_cast<uint32_t>(VideoMemoryPool::ShadowMap)] / kBytesPerMb;
        const bool bBudgetChanged = impl->VideoMemoryBudget.CommitLogIfChanged(result);
        if (bBudgetChanged || evictedTiles != impl->VtLoggedEvictedTiles ||
            evictedPages != impl->GeometryLoggedEvictedPages || vtUsedMb != impl->VtLoggedUsedMb ||
            shadowMapPoolMb != impl->ShadowMapLoggedPoolMb)
        {
            impl->VtLoggedEvictedTiles = evictedTiles;
            impl->GeometryLoggedEvictedPages = evictedPages;
            impl->VtLoggedUsedMb = vtUsedMb;
            impl->ShadowMapLoggedPoolMb = shadowMapPoolMb;
            // ジオメトリの使用量は、プールの区画の合計（外して返却待ちの区画も、提出の完了までは数える）
            const uint64_t geometryUsedBytes = impl->GeometryBuffers ? impl->GeometryBuffers->GetStats().UsedBytes : 0;
            if (result.bLimited)
            {
                NORVES_LOG_INFO(
                    "RenderResources",
                    "VRAM_POOLS cap_mb=%llu non_pool_mb=%llu vt_target_mb=%llu "
                    "vt_used_mb=%llu vt_evicted_tiles=%llu source=%s "
                    "geometry_target_mb=%llu geometry_used_mb=%llu "
                    "geometry_evicted_pages=%llu shadow_map_pool_mb=%llu geometry_demand_mb=%llu",
                    static_cast<unsigned long long>(result.CeilingBytes / kBytesPerMb),
                    static_cast<unsigned long long>(result.NonPoolBytes / kBytesPerMb),
                    static_cast<unsigned long long>(result.GetTargetBytes(VideoMemoryPool::VirtualTexture) / kBytesPerMb),
                    static_cast<unsigned long long>(vtUsedBytes / kBytesPerMb),
                    static_cast<unsigned long long>(evictedTiles),
                    result.bNonPoolEstimated ? "estimate" : "heap",
                    static_cast<unsigned long long>(result.GetTargetBytes(VideoMemoryPool::Geometry) / kBytesPerMb),
                    static_cast<unsigned long long>(geometryUsedBytes / kBytesPerMb),
                    static_cast<unsigned long long>(evictedPages),
                    static_cast<unsigned long long>(shadowMapPoolMb),
                    static_cast<unsigned long long>(result.PoolDemandBytes[static_cast<uint32_t>(VideoMemoryPool::Geometry)] /
                                                    kBytesPerMb));
            }
            else
            {
                NORVES_LOG_INFO("RenderResources",
                                "VRAM_POOLS cap_mb=none non_pool_mb=%llu vt_target_mb=none "
                                "vt_used_mb=%llu vt_evicted_tiles=%llu "
                                "geometry_target_mb=none geometry_used_mb=%llu "
                                "geometry_evicted_pages=%llu shadow_map_pool_mb=%llu",
                    static_cast<unsigned long long>(result.NonPoolBytes / kBytesPerMb),
                    static_cast<unsigned long long>(vtUsedBytes / kBytesPerMb),
                    static_cast<unsigned long long>(evictedTiles),
                    static_cast<unsigned long long>(geometryUsedBytes / kBytesPerMb),
                    static_cast<unsigned long long>(evictedPages),
                    static_cast<unsigned long long>(shadowMapPoolMb));
            }
        }
    }

    const VideoMemoryBudgetResult &RenderResources::GetVideoMemoryBudgetResult() const
    {
        return m_Impl->VideoMemoryBudgetLast;
    }

    void RenderResources::SetVideoMemoryPoolShare(VideoMemoryPool pool, uint32_t weight)
    {
        m_Impl->VideoMemoryBudget.SetPoolShare(pool, weight);
    }

    bool RenderResources::ReloadAssetRuntimeSnapshot(
        const Container::String& assetRoot,
        Container::TSharedPtr<const Asset::AssetSystem> candidate)
    {
        if (!m_Impl || !m_Impl->bInitialized || m_Impl->bShuttingDown)
        {
            NORVES_LOG_WARNING(
                "RenderResources",
                "Asset runtime snapshot reload rejected: reason=runtime_not_ready");
            return false;
        }
        if (assetRoot.empty())
        {
            NORVES_LOG_WARNING(
                "RenderResources",
                "Asset runtime snapshot reload rejected: reason=invalid_asset_root");
            return false;
        }
        if (!candidate)
        {
            NORVES_LOG_WARNING(
                "RenderResources",
                "Asset runtime snapshot reload rejected: reason=null_candidate");
            return false;
        }
        if (!m_Impl->TextureAssets || !m_Impl->ModelAssets)
        {
            NORVES_LOG_WARNING(
                "RenderResources",
                "Asset runtime snapshot reload rejected: reason=runtime_missing");
            return false;
        }

        TextureAssetRuntime& textureRuntime = *m_Impl->TextureAssets;
        ModelAssetRuntime& modelRuntime = *m_Impl->ModelAssets;
        ResourceIO::ModelCacheHandleBatch retired;
        const char* pRejectedReason = nullptr;
        uint64_t textureGeneration = 0;
        uint64_t modelGeneration = 0;
        {
            Thread::ScopedLock textureLock(textureRuntime.m_TextureAssetMutex);
            Thread::ScopedLock modelLock(modelRuntime.m_AssetMutex);
            const bool bTextureReady = textureRuntime.CanReloadSnapshotLocked();
            const bool bModelReady = modelRuntime.CanReloadSnapshotLocked();
            if (!bTextureReady)
            {
                pRejectedReason = "texture_busy_or_unbound";
            }
            else if (!bModelReady)
            {
                pRejectedReason = "model_busy_or_unbound";
            }
            else
            {
                textureRuntime.ApplyReloadSnapshotLocked(assetRoot, candidate);
                retired = modelRuntime.ApplyReloadSnapshotLocked(assetRoot, candidate);
                textureGeneration = textureRuntime.GetTextureAssetResolverLocked().GetGeneration();
                modelGeneration = modelRuntime.m_Generation;
            }
        }

        if (pRejectedReason != nullptr)
        {
            NORVES_LOG_WARNING(
                "RenderResources",
                "Asset runtime snapshot reload rejected: reason=%s",
                pRejectedReason);
            return false;
        }

        modelRuntime.ReleaseRetiredAfterReload(std::move(retired));
        NORVES_LOG_INFO(
            "RenderResources",
            "Asset runtime snapshot reload accepted: texture_generation=%llu model_generation=%llu",
            static_cast<unsigned long long>(textureGeneration),
            static_cast<unsigned long long>(modelGeneration));
        return true;
    }

    TextureAssetRuntime* RenderResources::GetTextureAssetRuntimeForTesting()
    {
        return m_Impl ? m_Impl->TextureAssets.get() : nullptr;
    }

    ModelAssetRuntime* RenderResources::GetModelAssetRuntimeForTesting()
    {
        return m_Impl ? m_Impl->ModelAssets.get() : nullptr;
    }

    void RenderResources::CloseAsyncAssetLoadAdmissionAndWait()
    {
        if (!m_Impl)
        {
            return;
        }

        if (m_Impl->ModelAssets)
        {
            m_Impl->ModelAssets->CloseAndDrain();
        }
        if (m_Impl->TextureAssets)
        {
            m_Impl->TextureAssets->CloseAndWait();
        }
    }

    void RenderResources::ClearAllResources()
    {
        // 描画スレッドで進行中の解放を待ち、残っている所有者からの解放を止める。
        if (m_Impl->MaterialLifetime)
        {
            Thread::ScopedLock lock(m_Impl->MaterialLifetime->Mutex);
            m_Impl->MaterialLifetime->Textures = nullptr;
        }
        m_Impl->MaterialLifetime.reset();
        m_Impl->TextureClearSerial.FetchAdd(1, std::memory_order_release);

        if (m_Impl->ModelAssets)
        {
            if (m_Impl->bShuttingDown)
            {
                m_Impl->ModelAssets->CloseAndDrain();
            }
            m_Impl->ModelAssets->CloseForResourceClear();
        }

        if (m_Impl->MaterialStore)
        {
            m_Impl->MaterialStore->Clear(m_Textures);
        }

        if (m_Impl->TextureAssets)
        {
            m_Impl->TextureAssets->ClearRuntimeResources();
        }

        if (m_Impl->ProceduralMeshes)
        {
            m_Impl->ProceduralMeshes->Clear();
        }

        if (m_Impl->SkinnedMeshes)
        {
            m_Impl->SkinnedMeshes->CollectReleasedResources();
        }

        if (m_Impl->MegaGeometryResources)
        {
            m_Impl->MegaGeometryResources->Clear();
        }

        if (m_Impl->VtStreamer)
        {
            // VT のテクスチャは GpuResources と一緒に消えるので、ストリーマの登録も解く（結んだページは GPU が使い終わるまで戻らない）
            m_Impl->VtStreamer->Clear();
        }
        {
            Container::VariableArray<Impl::PendingVirtualTexture> discarded;
            decltype(m_Impl->MaterialBindings) discardedBindings;
            Thread::ScopedLock vtLock(m_Impl->VtMutex);
            m_Impl->VtIndexByTexture.clear();
            m_Impl->VtPendingReady.swap(discarded);
            m_Impl->MaterialBindings.swap(discardedBindings);
            m_Impl->MaterialHandles.clear();
            m_Impl->MaterialBindingCount.Store(0);
#if NORVES_ENABLE_LOGGING
            m_Impl->WarnedMaterialPaths.clear();
#endif
        }

        {
            Thread::ScopedLock lock(m_Impl->PendingReleaseMutex);
            m_Impl->PendingReleases.clear();
        }
        if (m_Impl->GpuResources)
        {
            m_Impl->GpuResources->Clear();
        }

        if (!m_Impl->bShuttingDown && m_Impl->bInitialized)
        {
            m_Impl->MaterialLifetime = Container::MakeShared<MaterialTextureLifetime>();
            m_Impl->MaterialLifetime->Textures = &m_Textures;
        }
        if (!m_Impl->bShuttingDown && m_Impl->bInitialized &&
            m_Impl->ModelAssets && m_Impl->ModelAssets->IsBound())
        {
            m_Impl->ModelAssets->ReopenAfterClear();
        }
        if (!m_Impl->bShuttingDown && m_Impl->bInitialized && m_Impl->TextureAssets)
        {
            m_Impl->TextureAssets->ReopenAfterClear();
        }
    }

    void RenderResources::CleanupUnusedResources()
    {
        // TODO: reference-count based cleanup.
    }

    ResourceStats RenderResources::GetResourceStats() const
    {
        return m_Gpu.GetResourceStats();
    }

} // namespace NorvesLib::Core::Rendering

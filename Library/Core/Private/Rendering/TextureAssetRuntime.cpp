#include "Rendering/TextureAssetRuntime.h"

#include "Asset/AssetSystem.h"
#include "Engine/Engine.h"
#include "Rendering/CookedTextureUpload.h"
#include "Rendering/GpuResourceStore.h"
#include "Rendering/TextureAsyncLoadQueue.h"
#include "Rendering/TextureAssetLoader.h"
#include "Rendering/TextureAssetResolver.h"
#include "Rendering/TextureHandleCache.h"
#include "Rendering/TextureUploadProfile.h"

#include "Logging/LogMacros.h"
#include "RHI/IDevice.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        using LoadProfileClock = std::chrono::steady_clock;

        LoadProfileClock::time_point LoadProfileNow()
        {
            return LoadProfileClock::now();
        }

        double LoadProfileElapsedMs(LoadProfileClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(LoadProfileClock::now() - startTime).count();
        }

        uint32_t GetPixelTextureBytesPerPixel(TextureCreateInfo::Format format)
        {
            using Format = TextureCreateInfo::Format;
            switch (format)
            {
            case Format::R8_UNORM:
                return 1;
            case Format::RG8_UNORM:
            case Format::R16_UNORM:
                return 2;
            case Format::RGBA8_UNORM:
            case Format::RGBA8_SRGB:
            case Format::R10G10B10A2_UNORM:
            case Format::R11G11B10_FLOAT:
            case Format::R16G16_UNORM:
                return 4;
            case Format::RGBA16_FLOAT:
                return 8;
            case Format::RGBA32_FLOAT:
                return 16;
            default:
                return 0;
            }
        }

        const char *NormalizeProfileRole(const char *role, const char *fallback)
        {
            return (role != nullptr && role[0] != '\0') ? role : fallback;
        }

        const char *GetTextureLoadSourceName(TextureLoadSource source)
        {
            switch (source)
            {
            case TextureLoadSource::CookedNvtex:
                return "cooked_nvtex";
            case TextureLoadSource::LooseStbi:
                return "loose_stbi";
            case TextureLoadSource::LegacyFile:
            default:
                return "legacy_file";
            }
        }

        const char *GetCookedTextureUploadStatusName(CookedTextureUploadStatus status)
        {
            switch (status)
            {
            case CookedTextureUploadStatus::Success:
                return "Success";
            case CookedTextureUploadStatus::InvalidDevice:
                return "InvalidDevice";
            case CookedTextureUploadStatus::InvalidTexture:
                return "InvalidTexture";
            case CookedTextureUploadStatus::InvalidDimensions:
                return "InvalidDimensions";
            case CookedTextureUploadStatus::UnsupportedFormat:
                return "UnsupportedFormat";
            case CookedTextureUploadStatus::InvalidMipData:
                return "InvalidMipData";
            case CookedTextureUploadStatus::IntegerOverflow:
                return "IntegerOverflow";
            case CookedTextureUploadStatus::TextureCreationFailed:
                return "TextureCreationFailed";
            case CookedTextureUploadStatus::UploadFailed:
                return "UploadFailed";
            default:
                return "Unknown";
            }
        }
    }

    TextureAssetRuntime::TextureAssetRuntime()
        : m_TextureHandleCache(Container::MakeUnique<TextureHandleCache>())
    {
    }

    TextureAssetRuntime::~TextureAssetRuntime() = default;

    void TextureAssetRuntime::Bind(RHI::IDevice *pDevice, GpuResourceStore *pGpuResources)
    {
        if (!pDevice || !pGpuResources)
        {
            return;
        }

        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        m_pDevice = pDevice;
        m_pGpuResources = pGpuResources;
        if (!m_TextureAsyncLoads)
        {
            m_TextureAsyncLoads = Container::MakeUnique<TextureAsyncLoadQueue>();
        }
        m_bTerminallyQuiesced = false;
        m_TextureAsyncLoads->Reopen();
        m_bAcceptingAsyncLoads = true;
    }

    void TextureAssetRuntime::Unbind()
    {
        CloseAndWait();
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        m_pDevice = nullptr;
        m_pGpuResources = nullptr;
        m_bAcceptingAsyncLoads = false;
        m_TextureAsyncLoads.reset();
    }

    void TextureAssetRuntime::ClearRuntimeResources()
    {
        CloseForResourceClear();
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (m_TextureHandleCache)
        {
            m_TextureHandleCache->Clear();
        }
    }

    bool TextureAssetRuntime::IsBound() const noexcept
    {
        return m_pDevice != nullptr && m_pGpuResources != nullptr;
    }

    TextureAssetResolver &TextureAssetRuntime::GetTextureAssetResolverLocked()
    {
        if (!m_TextureAssetResolver)
        {
            m_TextureAssetResolver = Container::MakeUnique<TextureAssetResolver>();
        }

        return *m_TextureAssetResolver;
    }

    TextureAssetLoadPlan TextureAssetRuntime::BuildTextureLoadPlanLocked(
        const Container::String &path, TextureColorEncoding colorEncoding)
    {
        TextureAssetLoadPlan plan = GetTextureAssetResolverLocked().BuildTextureLoadPlan(path);
        if (colorEncoding == TextureColorEncoding::Srgb)
        {
            // 同じパスでも、既定の形式（UNORM）と sRGB は別々にキャッシュする。
            plan.bKeepSrgb = true;
            plan.CacheKey += "|srgb";
        }
        return plan;
    }

    bool TextureAssetRuntime::CanReloadSnapshotLocked() const
    {
        return IsBound() && m_TextureAsyncLoads &&
               !m_TextureAsyncLoads->HasPendingOrActiveFlush();
    }

    void TextureAssetRuntime::ApplyReloadSnapshotLocked(
        const Container::String& assetRoot,
        const Container::TSharedPtr<const Asset::AssetSystem>& candidate)
    {
        GetTextureAssetResolverLocked().ReplaceSnapshot(assetRoot, candidate);
        if (m_TextureHandleCache)
        {
            m_TextureHandleCache->Clear();
        }
    }

    TextureHandle TextureAssetRuntime::RegisterUploadedTexture(
        Container::TSharedPtr<RHI::ITexture> rhiTexture,
        const TextureCreateInfo &createInfo)
    {
        if (!IsBound() || !rhiTexture)
        {
            return TextureHandle::Invalid();
        }

        return m_pGpuResources->RegisterUploadedTexture(std::move(rhiTexture), createInfo);
    }

    void TextureAssetRuntime::ReleaseTexture(TextureHandle handle)
    {
        if (!m_pGpuResources)
        {
            return;
        }

        m_pGpuResources->ReleaseTexture(handle);
    }

    TextureHandle TextureAssetRuntime::CreateTexture(const TextureCreateInfo &createInfo,
                                                     const void *data,
                                                     size_t dataSize)
    {
        // sparse は Update で中身を作れない。初期データは渡せない（タイル単位で書き込む）。
        if (createInfo.bSparse && data && dataSize > 0)
        {
            NORVES_LOG_ERROR("TextureResources",
                             "sparseテクスチャに初期データは渡せません（タイル単位で書き込みます）: texture=%s",
                             createInfo.DebugName.c_str());
            return TextureHandle::Invalid();
        }

        uint32_t effectiveMipLevels = std::max(1u, createInfo.MipLevels);
        auto createStartTime = LoadProfileNow();
        auto* const creationOwner = m_pGpuResources;
        TextureHandle handle = IsBound() ? creationOwner->CreateTexture(createInfo) : TextureHandle::Invalid();
        // uploadや診断が例外で抜けても、返していないhandleの登録を残さない。
        struct CreationRegistration
        {
            GpuResourceStore* Owner;
            TextureHandle Handle;
            bool bReturned = false;
            CreationRegistration(GpuResourceStore* owner, TextureHandle handle) : Owner(owner), Handle(handle)
            {
            }
            CreationRegistration(const CreationRegistration&) = delete;
            CreationRegistration& operator=(const CreationRegistration&) = delete;
            ~CreationRegistration()
            {
                if (!bReturned && Owner && Handle.IsValid())
                {
                    Owner->ReleaseTexture(Handle);
                }
            }
        } registration(creationOwner, handle);
        double textureCreateMs = LoadProfileElapsedMs(createStartTime);
        const char *profileRole = GetTextureCreateUploadProfileRoleForCurrentThread();
        if (!handle.IsValid() || !data || dataSize == 0)
        {
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=texture_create_upload role=%s debug_name=\"%s\" data_size=%zu mip_levels=%u texture_create_ms=%.3f upload_ms=0.000 mipgen_ms=0.000 success=%d",
                            profileRole,
                            createInfo.DebugName.c_str(),
                            dataSize,
                            effectiveMipLevels,
                            textureCreateMs,
                            handle.IsValid() ? 1 : 0);
            registration.bReturned = true;
            return handle;
        }

        const GpuResourceStore::TextureUploadResult uploadResult =
            m_pGpuResources
                ? m_pGpuResources->UploadTextureData(handle, createInfo, data, dataSize)
                : GpuResourceStore::TextureUploadResult();

        bool bSuccess = handle.IsValid() &&
                        uploadResult.bTextureFound &&
                        uploadResult.bUploadAttempted &&
                        uploadResult.bUploadSucceeded &&
                        uploadResult.bMipgenSuccess;
        NORVES_LOG_INFO("AssetLoadProfile",
                        "stage=texture_create_upload role=%s debug_name=\"%s\" data_size=%zu mip_levels=%u texture_create_ms=%.3f upload_ms=%.3f mipgen_ms=%.3f success=%d",
                        profileRole,
                        createInfo.DebugName.c_str(),
                        dataSize,
                        effectiveMipLevels,
                        textureCreateMs,
                        uploadResult.UploadMs,
                        uploadResult.MipgenMs,
                        bSuccess ? 1 : 0);

        // 全ミップの転送に失敗したテクスチャは描画に使わせない。
        if (uploadResult.bUploadAttempted && !uploadResult.bUploadSucceeded)
        {
            return TextureHandle::Invalid();
        }

        registration.bReturned = true;
        return handle;
    }

    bool TextureAssetRuntime::SetTextureAssetRoot(const Container::String &assetRoot)
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (m_TextureAsyncLoads && m_TextureAsyncLoads->HasPendingOrActiveFlush())
        {
            NORVES_LOG_WARNING("TextureResources",
                               "SetTextureAssetRoot rejected while async texture loads are pending");
            return false;
        }

        GetTextureAssetResolverLocked().SetAssetRoot(assetRoot);

        if (m_TextureHandleCache)
        {
            m_TextureHandleCache->Clear();
        }
        return true;
    }

    bool TextureAssetRuntime::LoadTextureAssetManifestFromJsonText(
        const Container::String &jsonText,
        const Container::String &sourceName)
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (m_TextureAsyncLoads && m_TextureAsyncLoads->HasPendingOrActiveFlush())
        {
            NORVES_LOG_WARNING("TextureResources",
                               "LoadTextureAssetManifestFromJsonText rejected while async texture loads are pending");
            return false;
        }

        const bool bLoaded = GetTextureAssetResolverLocked().LoadManifestFromJsonText(jsonText, sourceName);

        if (m_TextureHandleCache)
        {
            m_TextureHandleCache->Clear();
        }
        return bLoaded;
    }

    bool TextureAssetRuntime::ResetTextureAssetManifest()
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (m_TextureAsyncLoads && m_TextureAsyncLoads->HasPendingOrActiveFlush())
        {
            NORVES_LOG_WARNING("TextureResources",
                               "ResetTextureAssetManifest rejected while async texture loads are pending");
            return false;
        }

        GetTextureAssetResolverLocked().ResetManifest();

        if (m_TextureHandleCache)
        {
            m_TextureHandleCache->Clear();
        }
        return true;
    }

    bool TextureAssetRuntime::SetTextureAssetFallbackMode(TextureAssetFallbackMode mode)
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (m_TextureAsyncLoads && m_TextureAsyncLoads->HasPendingOrActiveFlush())
        {
            NORVES_LOG_WARNING("TextureResources",
                               "SetTextureAssetFallbackMode rejected while async texture loads are pending");
            return false;
        }

        GetTextureAssetResolverLocked().SetFallbackMode(mode);

        if (m_TextureHandleCache)
        {
            m_TextureHandleCache->Clear();
        }
        return true;
    }

    PreparedTextureAsset TextureAssetRuntime::PrepareTextureAssetForWorker(
        const Container::String &requestPath,
        const Container::String &resolvedFallbackPath,
        const char *role,
        uint32_t requestId)
    {
        PreparedTextureAssetPlan plan;
        plan.Prepared.RequestPath = requestPath;
        plan.Prepared.ResolvedFallbackPath = resolvedFallbackPath;

        if (requestPath.empty())
        {
            plan.BlockedStatus = PreparedTextureAssetStatus::InvalidRequest;
            plan.BlockedReason = "request path is empty";
            return TextureAssetLoader::PrepareForWorker(plan, role, requestId);
        }

        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            plan = GetTextureAssetResolverLocked().BuildPreparedTexturePlan(requestPath, resolvedFallbackPath);
        }

        return TextureAssetLoader::PrepareForWorker(plan, role, requestId);
    }

    bool TextureAssetRuntime::ResolveCookedTextureRange(
        const Container::String &path,
        Asset::AssetCookedRange &outRange,
        Container::TSharedPtr<const Asset::AssetSystem> &outAssetSystem,
        Container::String *pOutReason)
    {
        TextureAssetLoadPlan plan;
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            plan = GetTextureAssetResolverLocked().BuildTextureLoadPlan(path);
        }
        if (!plan.bPathValid || !plan.bUseAssetSystem || !plan.AssetSystem)
        {
            if (pOutReason != nullptr)
            {
                *pOutReason = Container::String("テクスチャのパスをアセットマニフェスト経由で解決できない");
            }
            return false;
        }

        Container::AnsiString reason;
        if (!plan.AssetSystem->TryResolveCookedRange(plan.LogicalPath, Asset::AssetKind::Texture, outRange, &reason))
        {
            if (pOutReason != nullptr)
            {
                *pOutReason = Container::String(reason.c_str());
            }
            return false;
        }
        outAssetSystem = plan.AssetSystem;
        return true;
    }

    bool TextureAssetRuntime::IsPreparedTextureAssetCurrent(const PreparedTextureAsset &prepared) const
    {
        if (prepared.Generation == 0)
        {
            return false;
        }

        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        return m_TextureAssetResolver && m_TextureAssetResolver->IsGenerationCurrent(prepared.Generation);
    }

    TextureHandle TextureAssetRuntime::UploadPreparedTextureUncached(
        const PreparedTextureAsset &prepared,
        const char *role,
        uint32_t requestId)
    {
        const char *profileRole = NormalizeProfileRole(role, "main_render");
        if (!prepared.HasCookedPayload() || !IsBound())
        {
            return TextureHandle::Invalid();
        }

        auto payload = prepared.Payload;
        auto uploadStartTime = LoadProfileNow();
        if (Engine::GEngine)
        {
            Engine::GEngine->NoteGpuUploadAsset(prepared.RequestPath.c_str());
        }
        CookedTextureUploadResult uploadResult = CreateAndUploadCookedTexture(
            m_pDevice,
            payload->Texture,
            prepared.RequestPath);
        const double uploadMs = LoadProfileElapsedMs(uploadStartTime);
        NORVES_LOG_INFO("AssetLoadProfile",
                        "stage=texture_prepared_cooked_upload role=%s source=cooked_nvtex request_id=%u path=\"%s\" logical_path=\"%s\" width=%u height=%u mip_levels=%u layers=%u uploaded_bytes=%zu upload_ms=%.3f status=%s success=%d",
                        profileRole,
                        static_cast<unsigned int>(requestId),
                        prepared.RequestPath.c_str(),
                        prepared.LogicalPath.c_str(),
                        uploadResult.CreateInfo.Width,
                        uploadResult.CreateInfo.Height,
                        uploadResult.CreateInfo.MipLevels,
                        uploadResult.CreateInfo.ArraySize,
                        uploadResult.UploadedBytes,
                        uploadMs,
                        GetCookedTextureUploadStatusName(uploadResult.Status),
                        uploadResult.Succeeded() ? 1 : 0);

        if (!uploadResult.Succeeded())
        {
            return TextureHandle::Invalid();
        }

        return RegisterUploadedTexture(std::move(uploadResult.Texture), uploadResult.CreateInfo);
    }

    TextureHandle TextureAssetRuntime::FinalizePreparedTextureAsset(
        const PreparedTextureAsset &prepared,
        const char *role,
        uint32_t requestId)
    {
        const char *profileRole = NormalizeProfileRole(role, "main_render");
        if (!prepared.HasCookedPayload() || !IsBound())
        {
            return TextureHandle::Invalid();
        }

        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            if (!GetTextureAssetResolverLocked().IsGenerationCurrent(prepared.Generation))
            {
                return TextureHandle::Invalid();
            }

            const TextureHandle cachedHandle = m_TextureHandleCache
                                                   ? m_TextureHandleCache->Find(prepared.CacheKey)
                                                   : TextureHandle::Invalid();
            if (cachedHandle.IsValid())
            {
                return cachedHandle;
            }
        }

        const TextureHandle handle = UploadPreparedTextureUncached(prepared, profileRole, requestId);
        if (!handle.IsValid())
        {
            return TextureHandle::Invalid();
        }

        TextureHandle resultHandle = handle;
        bool bCached = false;
        bool bReleasedNewHandle = false;
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            const bool bCurrent = GetTextureAssetResolverLocked().IsGenerationCurrent(prepared.Generation);

            if (!bCurrent)
            {
                resultHandle = TextureHandle::Invalid();
                bReleasedNewHandle = true;
            }
            else
            {
                bCached = m_TextureHandleCache
                              ? m_TextureHandleCache->StoreIfAbsent(prepared.CacheKey, handle, &resultHandle)
                              : false;
                if (!bCached)
                {
                    bReleasedNewHandle = true;
                }
            }
        }

        if (bReleasedNewHandle && handle.IsValid())
        {
            if (resultHandle != handle || !resultHandle.IsValid())
            {
                ReleaseTexture(handle);
            }
        }

        NORVES_LOG_INFO("AssetLoadProfile",
                        "stage=texture_prepared_finalize role=%s source=cooked_nvtex request_id=%u path=\"%s\" cache_key=\"%s\" generation=%llu cached=%d released_new_handle=%d success=%d",
                        profileRole,
                        static_cast<unsigned int>(requestId),
                        prepared.RequestPath.c_str(),
                        prepared.CacheKey.c_str(),
                        static_cast<unsigned long long>(prepared.Generation),
                        bCached ? 1 : 0,
                        bReleasedNewHandle ? 1 : 0,
                        resultHandle.IsValid() ? 1 : 0);

        return resultHandle;
    }

    bool TextureAssetRuntime::TrySplitPreparedCookedTextureMip0RGBA8UNormLinear(
        const PreparedTextureAsset &prepared,
        PreparedCookedTextureMip0RGBA8UNormLinearSplit &outSplit,
        Container::String *pOutReason,
        const char *role,
        uint32_t requestId) const
    {
        return TextureAssetLoader::TrySplitPreparedCookedTextureMip0RGBA8UNormLinear(
            prepared,
            outSplit,
            pOutReason,
            role,
            requestId);
    }

    TextureHandle TextureAssetRuntime::LoadTexture(const Container::String &path)
    {
        if (!IsBound())
        {
            return TextureHandle::Invalid();
        }

        auto buildPlan = [this](const Container::String &requestPath)
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            return GetTextureAssetResolverLocked().BuildTextureLoadPlan(requestPath);
        };

        auto isGenerationCurrent = [this](uint64_t generation)
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            return GetTextureAssetResolverLocked().IsGenerationCurrent(generation);
        };

        TextureAssetLoadPlan plan = buildPlan(path);

        const TextureHandle cachedHandle = m_TextureHandleCache
                                               ? m_TextureHandleCache->Find(plan.CacheKey)
                                               : TextureHandle::Invalid();
        if (cachedHandle.IsValid())
        {
            return cachedHandle;
        }

        auto cacheTextureIfCurrent = [this, &isGenerationCurrent](const TextureAssetLoadPlan &loadPlan, TextureHandle handle)
        {
            if (!handle.IsValid() || !isGenerationCurrent(loadPlan.Generation))
            {
                return;
            }

            if (m_TextureHandleCache)
            {
                m_TextureHandleCache->Store(loadPlan.CacheKey, handle);
            }
        };

        auto uploadCpuTexture = [this, &cacheTextureIfCurrent](const TextureAssetLoadPlan &loadPlan,
                                                               TextureAssetCpuLoadResult &loadResult)
        {
            if (Engine::GEngine)
            {
                Engine::GEngine->NoteGpuUploadAsset(loadPlan.RequestPath.c_str());
            }
            TextureHandle handle = CreateTexture(
                loadResult.CreateInfo,
                loadResult.GetPixelData(),
                loadResult.PixelDataSize);
            if (handle.IsValid())
            {
                cacheTextureIfCurrent(loadPlan, handle);
                NORVES_LOG_INFO("TextureResources", "Texture loaded successfully");
            }

            return handle;
        };

        TextureAssetCpuLoadResult loadResult = TextureAssetLoader::LoadForCaller(plan);
        if (!loadResult.bSuccess)
        {
            return TextureHandle::Invalid();
        }

        if (loadResult.Source != TextureLoadSource::CookedNvtex || !loadResult.CookedTexture)
        {
            return uploadCpuTexture(plan, loadResult);
        }

        auto uploadStartTime = LoadProfileNow();
        if (Engine::GEngine)
        {
            Engine::GEngine->NoteGpuUploadAsset(plan.RequestPath.c_str());
        }
        CookedTextureUploadResult uploadResult = CreateAndUploadCookedTexture(
            m_pDevice,
            loadResult.CookedTexture->Texture,
            plan.RequestPath);
        const double uploadMs = LoadProfileElapsedMs(uploadStartTime);
        TextureHandle handle = uploadResult.Succeeded()
                                   ? RegisterUploadedTexture(uploadResult.Texture, uploadResult.CreateInfo)
                                   : TextureHandle::Invalid();
        NORVES_LOG_INFO("AssetLoadProfile",
                        "stage=texture_cooked_upload role=caller source=cooked_nvtex path=\"%s\" logical_path=\"%s\" width=%u height=%u mip_levels=%u layers=%u uploaded_bytes=%zu upload_ms=%.3f status=%s success=%d",
                        plan.RequestPath.c_str(),
                        plan.LogicalPath.c_str(),
                        uploadResult.CreateInfo.Width,
                        uploadResult.CreateInfo.Height,
                        uploadResult.CreateInfo.MipLevels,
                        uploadResult.CreateInfo.ArraySize,
                        uploadResult.UploadedBytes,
                        uploadMs,
                        GetCookedTextureUploadStatusName(uploadResult.Status),
                        handle.IsValid() ? 1 : 0);

        if (!handle.IsValid() && plan.FallbackMode == Asset::AssetFallbackMode::DebugAllowLooseFallback)
        {
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=texture_asset_debug_fallback role=caller source=loose_stbi path=\"%s\" logical_path=\"%s\" reason=\"cooked texture upload failed\"",
                            plan.RequestPath.c_str(),
                            plan.LogicalPath.c_str());
            TextureAssetCpuLoadResult fallbackResult = TextureAssetLoader::LoadLooseFileForCaller(
                plan,
                TextureLoadSource::LooseStbi);
            if (!fallbackResult.bSuccess)
            {
                return TextureHandle::Invalid();
            }
            return uploadCpuTexture(plan, fallbackResult);
        }

        cacheTextureIfCurrent(plan, handle);
        return handle;
    }

    uint32_t TextureAssetRuntime::LoadTextureAsync(const Container::String &path,
                                                   NorvesLib::Core::Delegate<void, TextureHandle> callback,
                                                   TextureColorEncoding colorEncoding)
    {
        TextureHandle cachedHandle = TextureHandle::Invalid();
        uint32_t requestId = 0;
        bool bSubmitted = false;

        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            if (!IsBound() || !m_bAcceptingAsyncLoads)
            {
                return 0;
            }

            if (!m_TextureAsyncLoads)
            {
                m_TextureAsyncLoads = Container::MakeUnique<TextureAsyncLoadQueue>();
            }

            TextureAssetLoadPlan plan = BuildTextureLoadPlanLocked(path, colorEncoding);
            m_AsyncPlanBuiltBarrierForTesting.InvokeIfBound(plan);

            cachedHandle = m_TextureHandleCache
                               ? m_TextureHandleCache->Find(plan.CacheKey)
                               : TextureHandle::Invalid();
            if (!cachedHandle.IsValid())
            {
                const uint32_t duplicateRequestId =
                    m_TextureAsyncLoads->TryAppendDuplicate(plan.CacheKey, callback);
                if (duplicateRequestId != 0)
                {
                    return duplicateRequestId;
                }

                auto request = m_TextureAsyncLoads->CreateRequest(
                    plan,
                    TextureAssetResolver::ToTextureAssetFallbackMode(plan.FallbackMode),
                    std::move(callback));
                if (!request)
                {
                    return 0;
                }

                auto taskFunction = [request, plan]()
                {
                    TextureAssetCpuLoadResult cpuResult = TextureAssetLoader::LoadForWorker(
                        plan,
                        request->RequestId);

                    auto &result = request->Result;
                    result.Path = std::move(cpuResult.Path);
                    result.ResolvedPath = std::move(cpuResult.ResolvedPath);
                    result.CacheKey = std::move(cpuResult.CacheKey);
                    result.LogicalPath = std::move(cpuResult.LogicalPath);
                    result.CreateInfo = std::move(cpuResult.CreateInfo);
                    result.PixelData = std::move(cpuResult.PixelData);
                    result.CookedTexture = std::move(cpuResult.CookedTexture);
                    result.Source = cpuResult.Source;
                    result.FallbackMode = cpuResult.FallbackMode;
                    result.AssetGeneration = cpuResult.AssetGeneration;
                    result.bKeepSrgb = plan.bKeepSrgb;
                    result.bSuccess = cpuResult.bSuccess;
                    if (plan.bKeepSrgb && result.CreateInfo.PixelFormat == TextureCreateInfo::Format::RGBA8_UNORM)
                    {
                        // ばらの元画像で読んだ sRGB の色も sRGB の形式で上げる
                        result.CreateInfo.PixelFormat = TextureCreateInfo::Format::RGBA8_SRGB;
                    }
                };

                request->Task = Thread::Task::Create(taskFunction, Thread::TaskPriority::NORMAL);
                const TextureAsyncLoadQueue::EnqueueResult enqueueResult =
                    m_TextureAsyncLoads->EnqueueOrAppendDuplicateAndSubmit(request);
                requestId = enqueueResult.RequestId;
                bSubmitted = enqueueResult.bSubmitted;
            }
        }

        if (cachedHandle.IsValid())
        {
            TextureAsyncLoadQueue::CallbackContextGuard callbackContext;
            callback.InvokeIfBound(cachedHandle);
            return 0;
        }

        if (bSubmitted)
        {
            NORVES_LOG_INFO("TextureResources", "Async texture load started: %s (RequestId=%u)",
                            path.c_str(), static_cast<unsigned int>(requestId));
        }

        return requestId;
    }

    TextureHandle TextureAssetRuntime::DetachCachedTexture(
        const Container::String &path, TextureColorEncoding colorEncoding, TextureHandle handle)
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (!IsBound())
        {
            return TextureHandle::Invalid();
        }

        const auto plan = BuildTextureLoadPlanLocked(path, colorEncoding);
        if (handle.IsValid())
        {
            if (m_TextureHandleCache)
            {
                m_TextureHandleCache->RemoveIfMatches(plan.CacheKey, handle);
            }
            return handle;
        }

        if (m_TextureAsyncLoads)
        {
            m_TextureAsyncLoads->DetachPending(plan.CacheKey);
        }
        return m_TextureHandleCache ? m_TextureHandleCache->Take(plan.CacheKey) : TextureHandle::Invalid();
    }

    uint32_t TextureAssetRuntime::CreateTextureAsyncFromPixels(
        const TextureCreateInfo &createInfo,
        Container::VariableArray<uint8_t> pixels,
        NorvesLib::Core::Delegate<void, TextureHandle> onReady)
    {
        const auto reject = [&](const char *reason) -> uint32_t
        {
            NORVES_LOG_WARNING("TextureResources", "画素要求を拒否しました（%s）: %s", createInfo.DebugName.c_str(), reason);
            return 0;
        };

        if (createInfo.Width == 0 || createInfo.Height == 0 || createInfo.Depth != 1 || createInfo.ArraySize != 1)
        {
            return reject("幅・高さは正の値、深さと配列の要素数は 1 が必要です");
        }
        if (createInfo.Type != TextureType::Texture2D)
        {
            return reject("2D のテクスチャだけに対応しています");
        }
        if (createInfo.bRenderTarget || createInfo.bDepthStencil)
        {
            return reject("レンダーターゲットと深度ステンシルには対応していません");
        }
        if (createInfo.bSparse || createInfo.MipLevels == 0 || createInfo.bInitialDataHasAllMips)
        {
            return reject("部分常駐と全ミップ同梱には対応していません。ミップ数は 1 以上が必要です");
        }
        if (createInfo.MipLevels > static_cast<uint32_t>(std::bit_width(std::max(createInfo.Width, createInfo.Height))))
        {
            return reject("ミップ数が画像の寸法から作れる段数を超えています");
        }

        const uint32_t bytesPerPixel = GetPixelTextureBytesPerPixel(createInfo.PixelFormat);
        if (bytesPerPixel == 0)
        {
            return reject("非圧縮の色形式が必要です");
        }
        const uint64_t rowPitch = static_cast<uint64_t>(createInfo.Width) * bytesPerPixel;
        if (rowPitch > UINT32_MAX)
        {
            return reject("1 行のバイト数が uint32_t の上限を超えています");
        }
        const uint64_t slicePitch = rowPitch * createInfo.Height;
        if (slicePitch > UINT32_MAX)
        {
            return reject("画像 1 枚のバイト数が uint32_t の上限を超えています");
        }
        if (pixels.size() != slicePitch)
        {
            return reject("画素列の長さがミップ 0 の画像 1 枚のバイト数と一致しません");
        }

        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (!IsAcceptingAsyncTextureRequestsLocked())
        {
            return reject("非同期テクスチャ要求の受付が閉じています");
        }

        Thread::ScopedLock pixelLock(m_PixelTextureMutex);
        const uint32_t requestId = m_NextPixelTextureRequestId;
        m_PendingPixelTextures.emplace_back(requestId, createInfo, std::move(pixels), std::move(onReady));
        if (++m_NextPixelTextureRequestId == 0)
        {
            m_NextPixelTextureRequestId = 1;
        }
        return requestId;
    }

    bool TextureAssetRuntime::IsAcceptingAsyncTextureRequests() const
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        return IsAcceptingAsyncTextureRequestsLocked();
    }

    bool TextureAssetRuntime::IsAcceptingAsyncTextureRequestsLocked() const
    {
        return IsBound() && m_bAcceptingAsyncLoads && !m_bTerminallyQuiesced;
    }

    uint64_t TextureAssetRuntime::GetAsyncTextureCancelSerial() const
    {
        return m_AsyncTextureCancelSerial.Load(std::memory_order_acquire);
    }

    uint32_t TextureAssetRuntime::FlushPendingPixelTextures()
    {
        // 資源消去は、切り離した要求の呼び戻しとその破棄が済むまで待つ。
        struct PixelTextureBatch
        {
            TextureAssetRuntime &Runtime;
            Container::VariableArray<PendingPixelTexture> Requests;

            ~PixelTextureBatch()
            {
                if (Requests.empty())
                {
                    return;
                }

                Requests.clear();
                Thread::ScopedLock pixelLock(Runtime.m_PixelTextureMutex);
                if (--Runtime.m_ActivePixelTextureFlushes == 0)
                {
                    Runtime.m_PixelTextureFlushFinished.NotifyAll();
                }
            }
        } batch{*this, {}};

        {
            Thread::ScopedLock pixelLock(m_PixelTextureMutex);
            if (m_PendingPixelTextures.empty())
            {
                return 0;
            }

            batch.Requests.swap(m_PendingPixelTextures);
            ++m_ActivePixelTextureFlushes;
        }

        for (auto &request : batch.Requests)
        {
            TextureHandle handle = TextureHandle::Invalid();
            const char *failureReason = nullptr;
            try
            {
                if (IsBound())
                {
                    handle = m_pGpuResources->CreateTexture(request.CreateInfo);
                }
                if (handle.IsValid())
                {
                    const auto result = m_pGpuResources->UploadTextureData(
                        handle, request.CreateInfo, request.Pixels.data(), request.Pixels.size());
                    if (!(result.bTextureFound && result.bUploadAttempted && result.bUploadSucceeded && result.bMipgenSuccess))
                    {
                        failureReason = "画素の転送またはミップ生成に失敗しました";
                    }
                }
                else
                {
                    failureReason = "テクスチャを作成できませんでした";
                }
            }
            catch (...)
            {
                failureReason = "テクスチャの作成または転送中に例外が発生しました";
            }

            if (failureReason)
            {
                if (handle.IsValid())
                {
                    ReleaseTexture(handle);
                    handle = TextureHandle::Invalid();
                }
                NORVES_LOG_ERROR("TextureResources", "画素要求 %u（%s）: %s",
                                 request.RequestId, request.CreateInfo.DebugName.c_str(), failureReason);
            }

            if (request.OnReady.IsBound())
            {
                try
                {
                    TextureAsyncLoadQueue::CallbackContextGuard callbackContext;
                    request.OnReady.Invoke(handle);
                }
                catch (...)
                {
                    NORVES_LOG_ERROR("TextureResources", "テクスチャの呼び戻し中に例外が発生しました（要求 %u）", request.RequestId);
                }
            }
            else if (handle.IsValid())
            {
                ReleaseTexture(handle);
            }
        }

        return static_cast<uint32_t>(batch.Requests.size());
    }

    uint32_t TextureAssetRuntime::FlushCompletedTextureLoads()
    {
        if (!IsBound())
        {
            return 0;
        }

        auto flushStartTime = LoadProfileNow();
        TextureAsyncLoadQueue::CompletedBatch completedBatch;
        uint32_t processedCount = 0;
        uint32_t successCount = 0;
        uint32_t failedCount = 0;
        double detachMs = 0.0;

        {
            auto detachStartTime = LoadProfileNow();
            if (m_TextureAsyncLoads)
            {
                completedBatch = m_TextureAsyncLoads->DetachCompletedRequests();
            }
            detachMs = LoadProfileElapsedMs(detachStartTime);
        }
        const uint32_t processedPixelCount = FlushPendingPixelTextures();
        auto &completedRequests = completedBatch.Requests;

        auto isGenerationCurrent = [this](uint64_t generation)
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            return GetTextureAssetResolverLocked().IsGenerationCurrent(generation);
        };

        auto cacheTextureIfCurrent = [this, &isGenerationCurrent](const TextureAsyncResult &result, TextureHandle handle)
        {
            if (!handle.IsValid() || !isGenerationCurrent(result.AssetGeneration))
            {
                return false;
            }

            if (m_TextureHandleCache)
            {
                m_TextureHandleCache->Store(result.CacheKey, handle);
            }
            return true;
        };

        auto loadLooseFallbackOnMain = [this](const TextureAsyncResult &result)
        {
            TextureAssetLooseDecodeResult decoded = TextureAssetLoader::DecodeLooseFallbackForMainRender(
                result.Path,
                result.LogicalPath,
                result.ResolvedPath);
            if (!decoded.bSuccess)
            {
                return TextureHandle::Invalid();
            }
            if (result.bKeepSrgb && decoded.CreateInfo.PixelFormat == TextureCreateInfo::Format::RGBA8_UNORM)
            {
                decoded.CreateInfo.PixelFormat = TextureCreateInfo::Format::RGBA8_SRGB;
            }

            ScopedTextureCreateUploadProfileRole profileRole("main_render");
            if (Engine::GEngine)
            {
                Engine::GEngine->NoteGpuUploadAsset(result.Path.c_str());
            }
            return CreateTexture(decoded.CreateInfo, decoded.PixelData.data(), decoded.PixelData.size());
        };

        auto takeCallbacksAndReleasePendingMap = [this](const Container::TSharedPtr<TextureAsyncRequest> &request)
        {
            TextureAsyncLoadQueue::CallbackList callbacks;
            if (!request)
            {
                return callbacks;
            }

            if (m_TextureAsyncLoads)
            {
                return m_TextureAsyncLoads->TakeCallbacksAndRelease(request);
            }

            callbacks = std::move(request->Callbacks);
            request->Callbacks.clear();
            return callbacks;
        };

        for (auto &request : completedRequests)
        {
            auto &result = request->Result;
            // 先に処理した要求のコールバックが、この要求を外して同じパスを読み直すことがある。
            const bool bReleased = !m_TextureAsyncLoads || !m_TextureAsyncLoads->IsRegistered(request);
            if (bReleased || !isGenerationCurrent(result.AssetGeneration))
            {
                ++failedCount;
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=texture_async_stale role=main_render source=%s request_id=%u path=\"%s\" cache_key=\"%s\" result_generation=%llu success=0 released=%d",
                                GetTextureLoadSourceName(result.Source),
                                static_cast<unsigned int>(request->RequestId),
                                result.Path.c_str(),
                                result.CacheKey.c_str(),
                                static_cast<unsigned long long>(result.AssetGeneration),
                                bReleased ? 1 : 0);

                auto callbacks = takeCallbacksAndReleasePendingMap(request);
                for (const auto &callback : callbacks)
                {
                    TextureAsyncLoadQueue::CallbackContextGuard callbackContext;
                    callback.InvokeIfBound(TextureHandle::Invalid());
                }

                result.PixelData.clear();
                result.PixelData.shrink_to_fit();
                result.CookedTexture.reset();
                ++processedCount;
                continue;
            }

            if (result.bSuccess)
            {
                TextureHandle handle = TextureHandle::Invalid();
                bool bDebugFallbackAttempted = false;
                bool bCached = false;
                if (result.Source == TextureLoadSource::CookedNvtex && result.CookedTexture)
                {
                    auto uploadStartTime = LoadProfileNow();
                    if (Engine::GEngine)
                    {
                        Engine::GEngine->NoteGpuUploadAsset(result.Path.c_str());
                    }
                    CookedTextureUploadResult uploadResult = CreateAndUploadCookedTexture(
                        m_pDevice,
                        result.CookedTexture->Texture,
                        result.Path);
                    const double uploadMs = LoadProfileElapsedMs(uploadStartTime);
                    handle = uploadResult.Succeeded()
                                 ? RegisterUploadedTexture(uploadResult.Texture, uploadResult.CreateInfo)
                                 : TextureHandle::Invalid();
                    NORVES_LOG_INFO("AssetLoadProfile",
                                    "stage=texture_cooked_upload role=main_render source=cooked_nvtex request_id=%u path=\"%s\" logical_path=\"%s\" width=%u height=%u mip_levels=%u layers=%u uploaded_bytes=%zu upload_ms=%.3f status=%s success=%d",
                                    static_cast<unsigned int>(request->RequestId),
                                    result.Path.c_str(),
                                    result.LogicalPath.c_str(),
                                    uploadResult.CreateInfo.Width,
                                    uploadResult.CreateInfo.Height,
                                    uploadResult.CreateInfo.MipLevels,
                                    uploadResult.CreateInfo.ArraySize,
                                    uploadResult.UploadedBytes,
                                    uploadMs,
                                    GetCookedTextureUploadStatusName(uploadResult.Status),
                                    handle.IsValid() ? 1 : 0);

                    if (!handle.IsValid() && TextureAssetResolver::AllowsDebugLooseFallback(result.FallbackMode))
                    {
                        bDebugFallbackAttempted = true;
                        NORVES_LOG_INFO("AssetLoadProfile",
                                        "stage=texture_asset_debug_fallback role=main_render source=loose_stbi path=\"%s\" logical_path=\"%s\" reason=\"cooked texture upload failed\"",
                                        result.Path.c_str(),
                                        result.LogicalPath.c_str());
                        handle = loadLooseFallbackOnMain(result);
                    }
                }
                else
                {
                    ScopedTextureCreateUploadProfileRole profileRole("main_render");
                    if (Engine::GEngine)
                    {
                        Engine::GEngine->NoteGpuUploadAsset(result.Path.c_str());
                    }
                    handle = CreateTexture(
                        result.CreateInfo,
                        result.PixelData.data(),
                        result.PixelData.size());
                }

                if (handle.IsValid())
                {
                    ++successCount;
                    bCached = cacheTextureIfCurrent(result, handle);

                    NORVES_LOG_INFO("TextureResources", "Async texture loaded: %s",
                                    result.Path.c_str());
                }
                else
                {
                    ++failedCount;
                    NORVES_LOG_ERROR("TextureResources", "Async texture GPU upload failed: %s",
                                     result.Path.c_str());
                }

                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=texture_async_upload_result role=main_render source=%s request_id=%u path=\"%s\" cache_key=\"%s\" generation=%llu debug_fallback=%d cached=%d success=%d",
                                GetTextureLoadSourceName(result.Source),
                                static_cast<unsigned int>(request->RequestId),
                                result.Path.c_str(),
                                result.CacheKey.c_str(),
                                static_cast<unsigned long long>(result.AssetGeneration),
                                bDebugFallbackAttempted ? 1 : 0,
                                bCached ? 1 : 0,
                                handle.IsValid() ? 1 : 0);

                auto callbacks = takeCallbacksAndReleasePendingMap(request);
                for (const auto &callback : callbacks)
                {
                    TextureAsyncLoadQueue::CallbackContextGuard callbackContext;
                    callback.InvokeIfBound(handle);
                }
            }
            else
            {
                ++failedCount;
                NORVES_LOG_ERROR("TextureResources", "Async texture load failed: %s",
                                 result.ResolvedPath.c_str());

                auto callbacks = takeCallbacksAndReleasePendingMap(request);
                for (const auto &callback : callbacks)
                {
                    TextureAsyncLoadQueue::CallbackContextGuard callbackContext;
                    callback.InvokeIfBound(TextureHandle::Invalid());
                }
            }

            result.PixelData.clear();
            result.PixelData.shrink_to_fit();
            result.CookedTexture.reset();
            ++processedCount;
        }

        if (processedCount > 0)
        {
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=texture_async_flush role=main_render processed=%u success=%u failed=%u detach_ms=%.3f flush_ms=%.3f",
                            static_cast<unsigned int>(processedCount),
                            static_cast<unsigned int>(successCount),
                            static_cast<unsigned int>(failedCount),
                            detachMs,
                            LoadProfileElapsedMs(flushStartTime));
        }

        return processedCount + processedPixelCount;
    }

    uint32_t TextureAssetRuntime::GetPendingAsyncLoadCount() const
    {
        if (!IsBound())
        {
            return 0;
        }

        const uint32_t loadCount = m_TextureAsyncLoads ? m_TextureAsyncLoads->GetPendingCount() : 0;
        Thread::ScopedLock pixelLock(m_PixelTextureMutex);
        return loadCount + static_cast<uint32_t>(m_PendingPixelTextures.size());
    }

    void TextureAssetRuntime::TakePendingPixelTextures(Container::VariableArray<PendingPixelTexture> &requests)
    {
        Thread::ScopedLock pixelLock(m_PixelTextureMutex);
        requests.swap(m_PendingPixelTextures);
    }

    void TextureAssetRuntime::WaitForPixelTextureFlushes()
    {
        Thread::ScopedLock pixelLock(m_PixelTextureMutex);
        m_PixelTextureFlushFinished.Wait(m_PixelTextureMutex, [this] { return m_ActivePixelTextureFlushes == 0; });
    }

    void TextureAssetRuntime::CloseAndWait()
    {
        Container::VariableArray<PendingPixelTexture> canceled;
        Delegate<void> closeHook;
        TextureAsyncLoadQueue* pQueue = nullptr;
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            m_bTerminallyQuiesced = true;
            m_bAcceptingAsyncLoads = false;
            TakePendingPixelTextures(canceled);
            m_AsyncTextureCancelSerial.FetchAdd(1, std::memory_order_release);
            closeHook = std::move(m_AdmissionCloseHookForTesting);
            m_AdmissionCloseHookForTesting.Clear();
            pQueue = m_TextureAsyncLoads.get();
        }

        canceled.clear();
        closeHook.InvokeIfBound();
        if (pQueue)
        {
            pQueue->CloseCancelAllAndWait();
        }
        WaitForPixelTextureFlushes();
    }

    void TextureAssetRuntime::CloseForResourceClear()
    {
        Container::VariableArray<PendingPixelTexture> canceled;
        TextureAsyncLoadQueue* pQueue = nullptr;
        {
            Thread::ScopedLock assetLock(m_TextureAssetMutex);
            m_bAcceptingAsyncLoads = false;
            TakePendingPixelTextures(canceled);
            m_AsyncTextureCancelSerial.FetchAdd(1, std::memory_order_release);
            pQueue = m_TextureAsyncLoads.get();
        }

        canceled.clear();

        if (pQueue)
        {
            pQueue->CloseCancelAllAndWait();
        }
        WaitForPixelTextureFlushes();
    }

    void TextureAssetRuntime::ReopenAfterClose()
    {
        Thread::ScopedLock assetLock(m_TextureAssetMutex);
        if (!m_bTerminallyQuiesced && IsBound() && m_TextureAsyncLoads)
        {
            m_TextureAsyncLoads->Reopen();
            m_bAcceptingAsyncLoads = true;
        }
    }

    void TextureAssetRuntime::ReopenAfterClear()
    {
        ReopenAfterClose();
    }
}

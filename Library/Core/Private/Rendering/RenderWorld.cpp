#include "Rendering/RenderWorld.h"
#include "RenderWorldAssetFlushPolicy.h"
#include "Rendering/AovExport.h"
#include "Rendering/QualityManager.h"
#include "Rendering/RenderResourceContexts.h"
#include "Rendering/SceneView.h"
#include "Rendering/Viewport.h"
#include "Resource/GLTFAnalyzer.h"
#include "RHI/IDevice.h"
#include "RHI/ISwapChain.h"
#include "Debug/StartupProfile.h"
#include "Debug/Stats.h"
#if NORVES_ENABLE_STATS
#include "Debug/FrameTimeline.h"
#include "Diagnostics/BuildInfo.h"
#include "Rendering/VideoMemoryBudgetLogGate.h"
#include <algorithm>
#include <cmath>
#endif
#include "Logging/LogMacros.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr float RenderScaleEpsilon = 0.0001f;
        constexpr uint32_t QualityTierWarmupFrameCount = 4u;

        float ClampRenderScale(float renderScale)
        {
            return std::isfinite(renderScale) ? std::clamp(renderScale, 0.5f, 1.0f) : 1.0f;
        }

#if NORVES_ENABLE_STATS
        // RenderingCoordinator.cpp の FrameGPUScopeName と同じ名前でフレーム全体の計測を識別する。
        constexpr const char* FrameGPUScopeName = "FrameGPU";
#endif

        using LoadProfileClock = std::chrono::steady_clock;

        LoadProfileClock::time_point LoadProfileNow()
        {
            return LoadProfileClock::now();
        }

        double LoadProfileElapsedMs(LoadProfileClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(LoadProfileClock::now() - startTime).count();
        }
    }

    bool RenderWorld::Initialize(const RenderWorldSettings &settings)
    {
        if (m_bInitialized)
        {
            LOG_WARNING("RenderWorld is already initialized");
            return true;
        }

        LOG_INFO("RenderWorld::Initialize() - Starting RHI initialization");

        m_Width = settings.Width;
        m_Height = settings.Height;
        m_RenderScale = ClampRenderScale(settings.RenderScale);
        m_bVSyncEnabled = settings.bVSync;
        m_bMultiThreadedRendering = settings.bEnableMultiThreadedRendering;
        m_Stats = RenderingStats{};
        m_bResizePending.Store(false, std::memory_order_release);
        m_bVSyncPending.Store(false, std::memory_order_release);
        m_bRenderScalePending.Store(false, std::memory_order_release);
        m_PendingWidth.Store(settings.Width, std::memory_order_release);
        m_PendingHeight.Store(settings.Height, std::memory_order_release);
        m_bAsyncAssetProducersQuiesced = false;

        // ========================================
        // 1. RHI Device (passed from Engine layer)
        // ========================================
        m_Device = settings.Device;
        if (!m_Device)
        {
            NORVES_LOG_ERROR("Rendering", "RHI Device is null - Engine must initialize RHI before RenderWorld");
            return false;
        }

        LOG_INFO("RHI Device received (API: %d)", static_cast<int>(m_Device->GetAPI()));

        // ========================================
        // 2. RenderingCoordinator初期化
        // ========================================
        RenderingCoordinatorSettings coordSettings;
        coordSettings.Device = m_Device;
        coordSettings.WindowHandle = settings.WindowHandle;
        coordSettings.Width = settings.Width;
        coordSettings.Height = settings.Height;
        coordSettings.RenderScale = m_RenderScale;
        coordSettings.BackBufferCount = settings.BackBufferCount;
        coordSettings.bVSync = settings.bVSync;
        coordSettings.HdrPresentation = m_bHdrPresentationPending ? m_PendingHdrPresentation : settings.HdrPresentation;
        coordSettings.bEnableMultiThreadedRendering = settings.bEnableMultiThreadedRendering;
        coordSettings.MaxDrawCallsPerFrame = settings.MaxDrawCallsPerFrame;
        coordSettings.bEnableValidation = settings.bEnableValidation;
        coordSettings.RenderGraphDumpOptions = settings.RenderGraphDumpOptions;
        coordSettings.MainViewRenderer = settings.MainViewRenderer;
        coordSettings.PathTracingSamplesPerFrame = settings.PathTracingSamplesPerFrame;
        coordSettings.PathTracingTransport = settings.PathTracingTransport;
        coordSettings.PathTracingPixelSamplingMode = settings.PathTracingPixelSamplingMode;
        coordSettings.PathTracingSampleBatch = settings.PathTracingSampleBatch;
        coordSettings.PathTracingDebug = settings.PathTracingDebug;
        coordSettings.RasterDirectBrdfMode = settings.RasterDirectBrdfMode;
        coordSettings.VisibilityBuffer = settings.VisibilityBuffer;
        coordSettings.SwRaster = settings.SwRaster;
        coordSettings.SwRasterMaxPixels = settings.SwRasterMaxPixels;
        coordSettings.bShadowProbe = settings.bShadowProbe;
        coordSettings.bShadowProbePointOnly = settings.bShadowProbePointOnly;
        coordSettings.bCaptureAov = settings.bCaptureAov;
        coordSettings.SunShadowMethod = settings.SunShadowMethod;
        coordSettings.PointLightShadowMethod = settings.PointLightShadowMethod;
        coordSettings.VsmPoolPages = settings.VsmPoolPages;
        coordSettings.InitialQualitySettings = settings.InitialQualitySettings;

        if (!m_RenderingCoordinator.Initialize(coordSettings))
        {
            NORVES_LOG_ERROR("Rendering", "Failed to initialize RenderingCoordinator");
            return false;
        }

        // ========================================
        // 3. RenderResources初期化
        // ========================================
        if (!m_RenderResources.Initialize(m_Device))
        {
            NORVES_LOG_ERROR("Rendering", "Failed to initialize RenderResources");
            return false;
        }
        ResourceIO::GLTFAnalyzer::ReopenAsyncAssetLoadAdmission();

        // RenderingCoordinatorにRenderResourcesを設定
        m_RenderingCoordinator.SetRenderResources(&m_RenderResources);

        // ========================================
        // 4. RenderThread初期化・起動（マルチスレッドレンダリング有効時のみ）
        // ========================================
        if (m_bMultiThreadedRendering)
        {
            if (!m_RenderThread.Initialize(&m_RenderingCoordinator))
            {
                NORVES_LOG_ERROR("Rendering", "Failed to initialize RenderThread");
                return false;
            }
            m_RenderThread.Start();
            LOG_INFO("RenderThread started (multi-threaded rendering enabled)");
        }

#if NORVES_ENABLE_STATS
        m_HitchDetector.Configure(NorvesLib::Debug::HitchDetectorSettings{});
        m_StartupSuppressionFrameCount = m_HitchDetector.GetSettings().StartupFrames;
        ResetFrameStats();
#endif
        m_bHdrPresentationPending = false;
        m_bInitialized = true;
        LOG_INFO("RenderWorld::Initialize() - Initialization completed successfully");
        return true;
    }

    void RenderWorld::SetQualityManager(QualityManager* manager)
    {
        m_QualityManager = manager;
    }

    void RenderWorld::Shutdown()
    {
        m_QualityManager = nullptr;
        if (!m_bInitialized)
        {
            return;
        }

#if NORVES_ENABLE_STATS
        const bool bWriteReport = m_PerfReportRecorder.IsActive();
        if (bWriteReport || !m_PendingHitches.empty())
        {
            CollectCompletedFrameTimings();
        }
        if (bWriteReport)
        {
            ProcessFrameBudgetSamples();
        }
        if (!m_PendingHitches.empty())
        {
            const auto* newest = m_FrameStatsHistory.GetNewest();
            for (const auto& hitch : m_PendingHitches)
            {
                const uint64_t latestFrameNumber = newest ? newest->FrameNumber : hitch.FrameNumber;
                ReportHitch(hitch, m_FrameStatsHistory.FindFrame(hitch.FrameNumber),
                            ComputeHitchSnapshotFrames(latestFrameNumber, hitch.FrameNumber), true);
            }
            m_PendingHitches.clear();
        }
        m_HitchDumpWriter.Stop();
        if (bWriteReport)
        {
            const auto history = GetFrameStatsSnapshot();
            NorvesLib::Debug::PerfReportInfo info;
            info.Configuration = Diagnostics::GetBuildInfo().Config;
            GetResolution(info.Width, info.Height);
            info.bVSync = IsVSyncEnabled();
            info.Scene = m_PerfReportScene;
            info.TickCount = m_RecordedFrameCount;
            info.RenderedFrameCount = GetRenderedFrameCount();
            info.HitchCount = GetHitchCount();
            info.DroppedGPUTimingFrameCount = history.DroppedGPUTimingFrameCount;
            info.DroppedRenderFrameTimingCount = history.DroppedRenderFrameTimingCount;
            m_PerfReportRecorder.Write(info, m_PerfBudgetChecker, m_VideoMemoryBreakdown);
        }
        if (m_bPerfReportTimingSubscribed)
        {
            m_RenderingCoordinator.RemoveGPUTimingSubscriber();
            m_bPerfReportTimingSubscribed = false;
        }
        SetFrameGPUTimeCollectionEnabled(false);
        if (m_bHitchTimingSubscribed)
        {
            m_RenderingCoordinator.RemoveGPUTimingSubscriber();
            m_bHitchTimingSubscribed = false;
        }
        if (m_bPerfTraceTimingSubscribed)
        {
            m_RenderingCoordinator.RemoveGPUTimingSubscriber();
            m_bPerfTraceTimingSubscribed = false;
        }
#endif

        LOG_INFO("RenderWorld::Shutdown() - Starting shutdown");

        QuiesceAsyncAssetProducersAndWait();

        // RenderThreadを先に停止してからリソース破棄へ進む
        // （Coordinatorのリソースへのアクセスが残らないようにする）
        m_RenderThread.Shutdown();
        if (m_Device)
        {
            m_Device->WaitIdle();
        }
        m_bResizePending.Store(false, std::memory_order_release);
        m_bVSyncPending.Store(false, std::memory_order_release);
        m_bRenderScalePending.Store(false, std::memory_order_release);

        // pre-device-teardown フック: RenderThread 停止済み(in-flight 参照なし)かつ
        // device 生存中(下記 m_Device.reset() より前)の地点でモジュールの RHI リソースを
        // 安全に解放させる。登録が無ければ no-op。
        if (m_PreDeviceTeardownHook)
        {
            m_PreDeviceTeardownHook(m_PreDeviceTeardownContext);
        }

        // RenderResourcesの終了（メッシュGPUリソース等の解放）
        m_RenderResources.Shutdown();

        // RenderingCoordinatorの終了（RHIリソース解放を含む）
        m_RenderingCoordinator.Shutdown();
#if NORVES_ENABLE_STATS
        ResetFrameStats();
        // RenderResources は終了後も配分結果を保持する。すぐ再初期化した場合は、次の取得が確実に済むまで使わない。
        m_PoolBudgetValidFromTicks = NorvesLib::Debug::FrameTimeline::NowTicks() +
            VideoMemoryBudgetLogGate::PollInterval.count() * NorvesLib::Debug::FrameTimeline::TicksPerSecond();
        m_AovObjectNamesByFrame.clear();
#endif

        // デバイス参照の解放（Engine層がRHI終了を管理）
        m_Device.reset();

        m_bHdrPresentationPending = false;
        m_bInitialized = false;
        LOG_INFO("RenderWorld::Shutdown() - Shutdown completed");
    }

    void RenderWorld::QuiesceAsyncAssetProducersAndWait()
    {
        if (m_bAsyncAssetProducersQuiesced)
        {
            return;
        }

        ResourceIO::GLTFAnalyzer::CloseAsyncAssetLoadAdmissionAndWait();
        m_RenderResources.CloseAsyncAssetLoadAdmissionAndWait();
        m_bAsyncAssetProducersQuiesced = true;
    }

    void RenderWorld::SetFixedFrameTime(float deltaSeconds, double totalSeconds)
    {
        m_RenderingCoordinator.SetFixedFrameTime(deltaSeconds, totalSeconds);
    }

    void RenderWorld::BeginFrame()
    {
        if (!m_bInitialized)
        {
            return;
        }

        // VRAM の予算と使用量を、初回と変化があったときだけログへ出す。
        m_RenderResources.PollVideoMemoryBudget();
#if NORVES_ENABLE_STATS
        // 再初期化後は、予算の取得間隔が過ぎてから始まった Tick で配分を読み直す。
        if (m_PreviousFrameStartTicks >= m_PoolBudgetValidFromTicks)
        {
            m_PoolBudgetValidFromTicks = 0;
            const auto& allocation = m_RenderResources.GetVideoMemoryBudgetResult();
            auto& memory = m_VideoMemoryBreakdown;
            memory.bLimited = allocation.bLimited;
            memory.CeilingBytes = allocation.CeilingBytes;
            memory.VirtualTextureTargetBytes = allocation.GetTargetBytes(VideoMemoryPool::VirtualTexture);
            memory.GeometryTargetBytes = allocation.GetTargetBytes(VideoMemoryPool::Geometry);
            memory.ShadowMapTargetBytes = allocation.GetTargetBytes(VideoMemoryPool::ShadowMap);
            memory.FixedPoolBytes = allocation.FixedPoolBytes;
            memory.NonPoolBytes = allocation.NonPoolBytes;
            memory.bNonPoolEstimated = allocation.bNonPoolEstimated;
            m_bHasVideoMemoryPoolStats = true;
            UpdateUnaccountedVideoMemory();
        }
#endif

        bool bRenderThreadQuiesced = false;

        // 垂直同期、HDR、倍率が反映済みの値に戻っていれば、描画の完了を待つ必要はない。
        DisplayChangeRequest request;
        bool bExpectedResizePending = true;
        if (m_bResizePending.CompareExchangeStrong(bExpectedResizePending,
                                                   false,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_acquire))
        {
            request.bHasSize = true;
            request.Width = m_PendingWidth.Load(std::memory_order_acquire);
            request.Height = m_PendingHeight.Load(std::memory_order_acquire);
        }
        if (m_bVSyncPending.Exchange(false, std::memory_order_acq_rel))
        {
            request.bVSync = m_bPendingVSync.Load(std::memory_order_acquire);
            request.bHasVSync = request.bVSync != m_RenderingCoordinator.IsVSyncEnabled();
        }
        if (m_bRenderScalePending.Exchange(false, std::memory_order_acq_rel))
        {
            request.RenderScale = m_PendingRenderScale.Load(std::memory_order_acquire);
            request.bHasRenderScale = std::abs(request.RenderScale - m_RenderingCoordinator.GetDisplayRenderScale()) >= RenderScaleEpsilon;
        }

        if (m_bHdrPresentationPending)
        {
            m_bHdrPresentationPending = false;
            request.HdrPresentation = m_PendingHdrPresentation;
            request.bHasHdrPresentation = request.HdrPresentation != m_RenderingCoordinator.GetHdrPresentation();
        }

        const bool bApplyDisplayChanges = request.bHasSize || request.bHasVSync ||
                                          request.bHasRenderScale || request.bHasHdrPresentation;
        if (bApplyDisplayChanges)
        {
            WaitForRender();
            bRenderThreadQuiesced = true;
            if (request.bHasSize)
            {
                m_Width = request.Width;
                m_Height = request.Height;
            }
            m_RenderingCoordinator.ApplyDisplayChanges(request);
        }

        // 取り出したティアはその時点で適用済みになるので、描画スレッドと GPU の完了を待ってから取り出す。
        QualityTier pendingQualityTier = QualityTier::High;
        bool bTierChanged = false;
        if (m_QualityManager != nullptr && m_QualityManager->HasPendingTier())
        {
            if (!bRenderThreadQuiesced)
            {
                WaitForRender();
                bRenderThreadQuiesced = true;
            }
            bTierChanged = m_QualityManager->ConsumePendingTier(pendingQualityTier);
        }

        // 資源の確認とウォームアップにも、次のパケットと同じ内部解像度を使う。
        if (m_QualityManager != nullptr && (bApplyDisplayChanges || bTierChanged))
        {
            const float scale = m_QualityManager->UpdateDynamicResolution(
                m_RenderingCoordinator.GetDisplayRenderScale(), m_RenderingCoordinator.GetNextFrameNumber(), {});
            m_RenderingCoordinator.SetDynamicRenderScale(scale);
#if NORVES_ENABLE_STATS
            SetFrameGPUTimeCollectionEnabled(m_QualityManager->IsDynamicResolutionActive());
#endif
        }

        if (bTierChanged)
        {
            const bool bRebuild = m_RenderingCoordinator.ApplyQualityTier(m_QualityManager->GetSettings(pendingQualityTier));
            NORVES_LOG_INFO("Rendering", "品質のティアを %s に切り替えました（資源の作り直し: %s）",
                            GetQualityTierName(pendingQualityTier), bRebuild ? "あり" : "なし");
            if (bRebuild && !m_RenderingCoordinator.RunWarmupFrames(QualityTierWarmupFrameCount))
            {
                NORVES_LOG_WARNING("Rendering", "品質のティアを切り替えた後のパイプラインのウォームアップを完了できませんでした");
            }
        }

        const bool bHasPendingAsyncAssets = HasPendingAssetLoads();
        bool bAssetGpuFlushWindowAcquired = false;
        if (m_RenderThread.IsRunning() && !bRenderThreadQuiesced && bHasPendingAsyncAssets)
        {
            bAssetGpuFlushWindowAcquired = m_RenderThread.TryAcquireAssetGpuFlushWindow();
        }

        const Detail::AssetGpuFlushAction assetFlushAction = Detail::DecideAssetGpuFlushAction(
            m_RenderThread.IsRunning(), bRenderThreadQuiesced, bAssetGpuFlushWindowAcquired,
            bHasPendingAsyncAssets);

        if (assetFlushAction == Detail::AssetGpuFlushAction::FlushAndRender)
        {
            Debug::ScopedStartupStage stage(bHasPendingAsyncAssets ? Debug::StartupStageNames::AssetFlush : nullptr);
            auto textureFlushStartTime = LoadProfileNow();
            uint32_t textureFlushProcessed = m_RenderResources.Textures().FlushCompletedTextureLoads();
            double textureFlushMs = LoadProfileElapsedMs(textureFlushStartTime);
            if (textureFlushProcessed > 0)
            {
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=renderworld_texture_flush role=main_render processed=%u ms=%.3f success=1",
                                static_cast<unsigned int>(textureFlushProcessed),
                                textureFlushMs);
            }

            m_RenderResources.MegaGeometry().FlushCompletedModelLoads(1);

            auto modelFlushStartTime = LoadProfileNow();
            ModelLoadResourceContext modelLoadContext{
                m_RenderResources.Textures(),
                m_RenderResources.MegaGeometry()};
            uint32_t modelFlushProcessed = ResourceIO::GLTFAnalyzer::FlushCompletedModelLoads(modelLoadContext);
            double modelFlushMs = LoadProfileElapsedMs(modelFlushStartTime);
            if (modelFlushProcessed > 0)
            {
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=renderworld_model_flush role=main_render processed=%u ms=%.3f success=1",
                                static_cast<unsigned int>(modelFlushProcessed),
                                modelFlushMs);
            }
            stage.SetSuccess();
        }

        if (assetFlushAction != Detail::AssetGpuFlushAction::DeferFlushAndSkipRender)
        {
            m_RenderingCoordinator.BeginFrame();
        }
    }

    void RenderWorld::Render()
    {
        if (!m_bInitialized)
        {
            return;
        }

#if NORVES_ENABLE_STATS
        auto &statsManager = NorvesLib::Debug::StatsManager::Get();
        const bool bTraceActive = statsManager.IsTraceActive();
        std::chrono::high_resolution_clock::time_point renderPrepareStartTime;
        if (bTraceActive)
        {
            renderPrepareStartTime = std::chrono::high_resolution_clock::now();
        }
#endif

        // GT側の作業: シーン収集 → DrawCommandスナップショット生成
        // 実際の描画（swapchain acquire/submit/present）はEndFrame経由でRTまたはSTが担当。
        m_RenderingCoordinator.CollectScene();
        m_RenderingCoordinator.GenerateDrawCommands();

#if NORVES_ENABLE_STATS
        if (bTraceActive)
        {
            auto renderPrepareEndTime = std::chrono::high_resolution_clock::now();
            const float renderPrepareTimeMs =
                std::chrono::duration<float, std::milli>(renderPrepareEndTime - renderPrepareStartTime).count();
            statsManager.SetRenderPrepareTimeMs(renderPrepareTimeMs);
        }
#endif
    }

    void RenderWorld::CollectScene()
    {
        if (!m_bInitialized)
        {
            return;
        }

        m_RenderingCoordinator.CollectScene();
    }

    void RenderWorld::SetMainCamera(const CameraProxy &camera)
    {
#if NORVES_BUILD_DEVELOPMENT
        ++m_MainCameraWriteCount;
#endif
        m_RenderingCoordinator.SetMainCamera(camera);
    }

    void RenderWorld::SetSkyAtmosphere(const SkyAtmosphereParameters& parameters)
    {
        m_RenderingCoordinator.SetSkyAtmosphere(parameters);
    }

    void RenderWorld::SetDDGIVolumeParameters(const DDGIVolumeParameters& parameters)
    {
        m_RenderingCoordinator.SetDDGIVolumeParameters(parameters);
    }

    void RenderWorld::SetVolumetricFogParameters(const VolumetricFogParameters& parameters)
    {
        m_RenderingCoordinator.SetVolumetricFogParameters(parameters);
    }

    void RenderWorld::SetAccessibilityRenderSettings(const AccessibilityRenderSettings& settings)
    {
        m_RenderingCoordinator.SetAccessibilityRenderSettings(settings);
    }

    void RenderWorld::SetPaleFlatParameters(const PaleFlatParameters& parameters)
    {
        m_RenderingCoordinator.SetPaleFlatParameters(parameters);
    }

    void RenderWorld::SetWindParameters(const WindParameters& parameters)
    {
        m_RenderingCoordinator.SetWindParameters(parameters);
    }

    void RenderWorld::SetRainTuning(const RainTuning& tuning)
    {
        m_RenderingCoordinator.SetRainTuning(tuning);
    }

    void RenderWorld::SetEnvironmentParameters(const EnvironmentParameters& parameters)
    {
        m_RenderingCoordinator.SetEnvironmentParameters(parameters);
    }

    void RenderWorld::SetVertexAnimationTestDisplacementEnabled(bool bEnabled)
    {
        m_RenderingCoordinator.SetVertexAnimationTestDisplacementEnabled(bEnabled);
    }

    void RenderWorld::SetSkyOcclusionParameters(const SkyOcclusionParameters& parameters)
    {
        m_RenderingCoordinator.SetSkyOcclusionParameters(parameters);
    }

    SkyOccluderHandle RenderWorld::RegisterSkyOccluder(const SkyOccluderProxy& proxy)
    {
        return m_RenderingCoordinator.RegisterSkyOccluder(proxy);
    }

    void RenderWorld::UpdateSkyOccluder(SkyOccluderHandle handle, const SkyOccluderProxy& proxy)
    {
        m_RenderingCoordinator.UpdateSkyOccluder(handle, proxy);
    }

    void RenderWorld::UnregisterSkyOccluder(SkyOccluderHandle handle)
    {
        m_RenderingCoordinator.UnregisterSkyOccluder(handle);
    }

    void RenderWorld::CollectRainOccluders(float x, float z, Container::VariableArray<SkyOccluderProxy>& out) const
    {
        m_RenderingCoordinator.CollectRainOccluders(x, z, out);
    }

    LocalFogVolumeHandle RenderWorld::RegisterLocalFogVolume(const LocalFogVolumeProxy& proxy)
    {
        return m_RenderingCoordinator.RegisterLocalFogVolume(proxy);
    }

    void RenderWorld::UpdateLocalFogVolume(LocalFogVolumeHandle handle, const LocalFogVolumeProxy& proxy)
    {
        m_RenderingCoordinator.UpdateLocalFogVolume(handle, proxy);
    }

    void RenderWorld::UnregisterLocalFogVolume(LocalFogVolumeHandle handle)
    {
        m_RenderingCoordinator.UnregisterLocalFogVolume(handle);
    }

    void RenderWorld::SetStaticEnvironmentIntensityScale(float scale)
    {
        m_RenderingCoordinator.SetStaticEnvironmentIntensityScale(scale);
    }

    void RenderWorld::SetStaticEnvironmentMaxRadiance(float maxRadiance)
    {
        m_RenderingCoordinator.SetStaticEnvironmentMaxRadiance(maxRadiance);
    }

    void RenderWorld::SetStaticEnvironmentUniformRadiance(bool bEnabled, const Math::Vector3& radiance)
    {
        m_RenderingCoordinator.SetStaticEnvironmentUniformRadiance(bEnabled, radiance);
    }

    void RenderWorld::SetSunShadowParameters(const SunShadowParameters& parameters)
    {
        m_RenderingCoordinator.SetSunShadowParameters(parameters);
    }

    void RenderWorld::SetSunShadowMaxDistance(float distance)
    {
        m_RenderingCoordinator.SetSunShadowMaxDistance(distance);
    }

    void RenderWorld::SetSkinnedViewCullingEnabled(bool bEnabled)
    {
        m_RenderingCoordinator.SetSkinnedViewCullingEnabled(bEnabled);
    }

    void RenderWorld::SetAerialPerspective(const AerialPerspectiveParameters& parameters)
    {
        m_RenderingCoordinator.SetAerialPerspective(parameters);
    }

    void RenderWorld::SetCloudLayer(const CloudLayerParameters& parameters)
    {
        m_RenderingCoordinator.SetCloudLayer(parameters);
    }

    void RenderWorld::SetCloudShadow(const CloudShadowParameters& parameters)
    {
        m_RenderingCoordinator.SetCloudShadow(parameters);
    }

    void RenderWorld::SetFoliageSource(FoliageSourceSlot slot, const FoliageScene& foliage)
    {
        const uint32_t sourceIndex = static_cast<uint32_t>(slot);
        if (sourceIndex >= static_cast<uint32_t>(FoliageSourceSlot::Count))
        {
            return;
        }

        m_FoliageSources[sourceIndex] = foliage;

        FoliageScene composed;
        composed.Wind = m_FoliageSources[static_cast<uint32_t>(FoliageSourceSlot::Scene)].Wind;
        for (const FoliageScene& source : m_FoliageSources)
        {
            composed.Batches.insert(composed.Batches.end(), source.Batches.begin(), source.Batches.end());
        }
        m_RenderingCoordinator.SetFoliage(composed);
    }

    void RenderWorld::SetGrassField(Container::TSharedPtr<const GrassFieldRenderData> grassField)
    {
        m_RenderingCoordinator.SetGrassField(std::move(grassField));
    }

    void RenderWorld::SetWorldFieldInteractors(Container::Span<const WorldFieldInteractor> interactors)
    {
        m_RenderingCoordinator.SetWorldFieldInteractors(interactors);
    }

    void RenderWorld::SetWorldFieldDryness(Container::Span<const WorldFieldDrynessSource> sources)
    {
        m_RenderingCoordinator.SetWorldFieldDryness(sources);
    }

    void RenderWorld::SetGasSimulationScene(const GasSimulationScene& scene)
    {
        m_RenderingCoordinator.SetGasSimulationScene(scene);
    }

    void RenderWorld::SetWorldFieldPuddles(Container::Span<const WorldFieldPuddleSource> sources)
    {
        m_RenderingCoordinator.SetWorldFieldPuddles(sources);
    }

    void RenderWorld::SetGridSimulationInputs(Container::Span<const GridSimulationFrameInput> inputs)
    {
        m_RenderingCoordinator.SetGridSimulationInputs(inputs);
    }

    void RenderWorld::SetRibbonTrails(const RibbonTrailScene& trails)
    {
        m_RenderingCoordinator.SetRibbonTrails(trails);
    }

    void RenderWorld::SetDecals(const DecalScene& decals)
    {
        m_RenderingCoordinator.SetDecals(decals);
    }

    void RenderWorld::SetGpuParticleFrame(const GpuParticleScene& frame)
    {
        m_RenderingCoordinator.SetGpuParticleFrame(frame);
    }

    void RenderWorld::SetExtensionBytes(Identity name, uint64_t layoutHash, uint32_t elementSize, uint32_t count, const void* data)
    {
        m_RenderingCoordinator.GetExtensionDataStore().SetBytes(name, layoutHash, elementSize, count, data);
    }

    void RenderWorld::SetDistortions(const DistortionScene& distortions)
    {
        m_RenderingCoordinator.SetDistortions(distortions);
    }

    void RenderWorld::SetDeterministicCapture(bool bEnabled)
    {
        m_RenderingCoordinator.SetDeterministicCapture(bEnabled);
    }

    void RenderWorld::BeginDeterministicEpoch()
    {
        m_RenderingCoordinator.BeginDeterministicEpoch();
    }

    void RenderWorld::EndFrame()
    {
        if (!m_bInitialized)
        {
            return;
        }

        // パケットを確定（Writing→Ready）して返す
        FramePacket *packet = m_RenderingCoordinator.EndFrame();

#if NORVES_ENABLE_STATS
        if (packet && m_bFrameStatsOpen)
        {
            auto* record = m_FrameStatsHistory.GetNewest();
            record->RenderFrameNumber = packet->FrameNumber;
            record->bHasRenderFrame = true;
        }

        // 同じ要求が複数のパケットに載るため、確定したパケットごとに名前を写す。
        if (packet && packet->CaptureRequest.IsValid() && packet->CaptureRequest.bIncludeAov)
        {
            constexpr size_t MaxAovObjectNameFrames = 8;
            if (m_AovObjectNamesByFrame.size() >= MaxAovObjectNameFrames)
            {
                m_AovObjectNamesByFrame.erase(m_AovObjectNamesByFrame.begin());
            }
            m_AovObjectNamesByFrame.push_back({
                packet->CaptureRequest.RequestId, packet->FrameNumber, BuildAovObjectNameSnapshot()});
        }
#endif

        if (m_bMultiThreadedRendering && m_RenderThread.IsRunning())
        {
            // ========================================
            // MT経路: RenderThreadにパケットを渡して非同期描画
            // ========================================
            // NotifyNewFrame内でpacketはQueued状態に遷移されるため
            // 以後はRenderThreadの所有として扱う。
            if (packet)
            {
                m_RenderThread.NotifyNewFrame(packet);
            }
        }
        else
        {
            // ========================================
            // ST経路: GameThreadでインライン描画
            // ========================================
            m_RenderingCoordinator.RenderFrame(packet);
            m_RenderingCoordinator.ReleasePacket(packet);
        }

        // 統計更新
        m_Stats.FrameNumber++;
#if NORVES_ENABLE_STATS
        if (NorvesLib::Debug::StatsManager::Get().IsTraceActive())
        {
            const RenderingCoordinatorStatsSnapshot coordinatorSnapshot =
                m_RenderingCoordinator.GetStatsSnapshot();
            const Debug::RenderingStats coordStats = coordinatorSnapshot.Stats;
            m_Stats.DeltaTime = coordStats.DeltaTime;
            m_Stats.FPS = coordStats.FPS;
            m_Stats.DrawCalls = coordStats.DrawCalls;
            m_Stats.TrianglesRendered = coordStats.TrianglesRendered;
            m_Stats.VisibleObjects = coordStats.VisibleObjects;
            m_Stats.GameThreadTimeMs = coordStats.GameThreadTimeMs;
            m_Stats.GPUTimeMs = coordStats.GPUTimeMs;
        }
#endif
    }

    bool RenderWorld::HasPendingAssetLoads() const
    {
        return m_RenderResources.Textures().GetPendingAsyncLoadCount() > 0 ||
               m_RenderResources.MegaGeometry().GetPendingAsyncModelLoadCount() > 0 ||
               ResourceIO::GLTFAnalyzer::GetPendingAsyncModelLoadCount() > 0;
    }

    bool RenderWorld::HasPendingAsyncAssets() const
    {
        return HasPendingAssetLoads() || m_RenderResources.MegaGeometry().HasPendingGpuUploads() ||
               m_RenderResources.MegaGeometry().HasPendingPageStreaming();
    }

    uint64_t RenderWorld::GetRenderedFrameCount() const
    {
        if (m_bMultiThreadedRendering && m_RenderThread.IsRunning())
        {
            return m_RenderThread.m_PublishedFramesRendered.Load(std::memory_order_acquire);
        }
        return m_Stats.FrameNumber;
    }

    void RenderWorld::WaitForRender()
    {
        if (m_RenderThread.IsRunning())
        {
            m_RenderThread.WaitForIdle();
        }

        if (m_Device)
        {
            m_Device->WaitIdle();
        }
    }

    FrameCaptureRequestResult RenderWorld::RequestFrameCapture()
    {
        return RequestFrameCapture(FrameCaptureRequest{});
    }

    FrameCaptureRequestResult RenderWorld::RequestFrameCapture(
        const FrameCaptureRequest& request)
    {
        if (!m_bInitialized)
        {
            return {};
        }

        return m_RenderingCoordinator.RequestFrameCapture(request);
    }

    bool RenderWorld::TryConsumeCapturedFrame(CapturedFrame& outFrame)
    {
        if (!m_bInitialized)
        {
            outFrame = CapturedFrame{};
            return false;
        }

        if (!m_RenderingCoordinator.TryConsumeCapturedFrame(outFrame))
        {
            return false;
        }

#if NORVES_ENABLE_STATS
        // 要求 ID は受付順に増えるため、受け取った要求以前の記録は表の先頭に並ぶ。
        const auto first = m_AovObjectNamesByFrame.begin();
        const auto end = m_AovObjectNamesByFrame.end();
        auto firstNewer = first;
        for (; firstNewer != end && firstNewer->RequestId <= outFrame.RequestId; ++firstNewer)
        {
            if (outFrame.Aov.bValid && firstNewer->RequestId == outFrame.RequestId &&
                firstNewer->FrameNumber == outFrame.FrameNumber)
            {
                ApplyAovObjectNameSnapshot(*firstNewer->Snapshot, outFrame.Aov.Camera);
            }
        }
        m_AovObjectNamesByFrame.erase(first, firstNewer);
#endif
        return true;
    }

#if NORVES_ENABLE_STATS
    void RenderWorld::ConfigureFrameDiagnostics(const FrameDiagnosticsSettings& settings)
    {
        if (!m_bInitialized)
        {
            return;
        }

        m_RenderingCoordinator.SetGPUTimingSubscriptionsDisabled(settings.bDisableGPUTimingSubscriptions);
        if (!m_bHitchTimingSubscribed)
        {
            m_RenderingCoordinator.AddGPUTimingSubscriber();
            m_bHitchTimingSubscribed = true;
        }
        if (settings.bPerfTraceRequested && !m_bPerfTraceTimingSubscribed)
        {
            m_RenderingCoordinator.AddGPUTimingSubscriber();
            m_bPerfTraceTimingSubscribed = true;
        }
        else if (!settings.bPerfTraceRequested && m_bPerfTraceTimingSubscribed)
        {
            m_RenderingCoordinator.RemoveGPUTimingSubscriber();
            m_bPerfTraceTimingSubscribed = false;
        }

        m_PerfReportRecorder.Start(settings.PerfReportPath);
        m_PerfReportScene = settings.Scene;
        if (m_PerfReportRecorder.IsActive() && !m_bPerfReportTimingSubscribed)
        {
            m_RenderingCoordinator.AddGPUTimingSubscriber();
            m_bPerfReportTimingSubscribed = true;
        }
        else if (!m_PerfReportRecorder.IsActive() && m_bPerfReportTimingSubscribed)
        {
            m_RenderingCoordinator.RemoveGPUTimingSubscriber();
            m_bPerfReportTimingSubscribed = false;
        }

        NorvesLib::Debug::HitchDetectorSettings detectorSettings{};
        const bool bLoaded = NorvesLib::Debug::LoadHitchDetectorSettings(detectorSettings);
        m_HitchDetector.Configure(detectorSettings);
        m_StartupSuppressionFrameCount = detectorSettings.StartupFrames;

        NorvesLib::Debug::PerfBudgetSettings budgetSettings{};
        if (!NorvesLib::Debug::LoadPerfBudgetSettings(budgetSettings))
        {
            budgetSettings = {};
        }
        m_PerfBudgetChecker.Configure(budgetSettings);

        const auto& directory = settings.HitchDumpDirectory;
        if (!directory.empty() && !m_HitchDumpWriter.Start(directory))
        {
            NORVES_LOG_WARNING("Stats", "ヒッチの記録の書き出しを開始できません。出力先は %s です。", directory.c_str());
        }
        NORVES_LOG_INFO("Stats", "ヒッチの閾値は最大値（中央値 × %g、予算 %g ms × %g、下限 %g ms）。"
                        "中央値は直近 %u フレーム、起動後の除外は %u フレーム。設定ファイルは%s。"
                        "購読による GPU 計測は%s。書き出し先は %s。",
                        detectorSettings.MedianScale, detectorSettings.FrameBudgetMs, detectorSettings.BudgetScale,
                        detectorSettings.MinimumMs, detectorSettings.WindowFrames, detectorSettings.StartupFrames,
                        bLoaded ? "読み込み済み" : "未読込（既定値を使用）",
                        settings.bDisableGPUTimingSubscriptions ? "--no-gpu-timing で停止" : "有効",
                        m_HitchDumpWriter.IsRunning() ? directory.c_str() : "なし");
        NORVES_LOG_INFO("Stats", "フレームの予算は %g ms（0 は予算なし）。予算を設定した描画パスは %u 件。",
                        budgetSettings.FrameMs, static_cast<uint32_t>(budgetSettings.Passes.size()));
    }

    void RenderWorld::SetFrameGPUTimeCollectionEnabled(bool bEnabled)
    {
        if (!m_bInitialized || m_bFrameGPUTimeCollectionEnabled == bEnabled)
        {
            return;
        }
        if (bEnabled)
        {
            m_RenderingCoordinator.AddGPUTimingSubscriber();
        }
        else
        {
            m_RenderingCoordinator.RemoveGPUTimingSubscriber();
        }
        m_bFrameGPUTimeCollectionEnabled = bEnabled;
        m_CompletedFrameGPUTimes.clear();
    }

    void RenderWorld::ConsumeCompletedFrameGPUTimes(Container::VariableArray<FrameGPUTime>& outTimes)
    {
        outTimes.assign(m_CompletedFrameGPUTimes.begin(), m_CompletedFrameGPUTimes.end());
        m_CompletedFrameGPUTimes.clear();
    }

    void RenderWorld::ResetFrameStats()
    {
        m_PendingHitches.clear();
        m_FrameStatsHistory.Reset();
        m_PerfBudgetChecker.Reset();
        m_PerfReportRecorder.Reset();
        m_PerfReportScene.clear();
        m_VideoMemoryBreakdown = {};
        m_bHasVideoMemoryPoolStats = false;
        m_UnreadGPUTimings.clear();
        m_UnreadDroppedGPUFrameCount = 0u;
        m_PreviousFrameStartTicks = 0;
        m_bFrameStatsOpen = false;
        m_RecordedFrameCount = 0u;
    }

    void RenderWorld::BeginFrameStats(uint64_t frameNumber, int64_t nowTicks)
    {
        if (!m_bInitialized)
        {
            return;
        }

        using NorvesLib::Debug::FrameTimeline;
        const auto ticksToMs = [](int64_t ticks)
        {
            return static_cast<float>(static_cast<double>(ticks) * 1000.0 / static_cast<double>(FrameTimeline::TicksPerSecond()));
        };
        if (m_bFrameStatsOpen && nowTicks > m_PreviousFrameStartTicks)
        {
            auto* previous = m_FrameStatsHistory.GetNewest();
            previous->FrameMs = ticksToMs(nowTicks - m_PreviousFrameStartTicks);
            previous->bFrameMsValid = true;
        }

        CollectCompletedFrameTimings();
        ProcessFrameBudgetSamples();

        // タイムラインはまだ前フレームだが、報告にかかる時間は今回の Tick に含まれる。
        const uint64_t latestFrameNumber = frameNumber > 0u ? frameNumber - 1u : 0u;
        int64_t diagnosticTicks = 0;
        const auto reportAndMeasure = [&](const PendingHitch& hitch, const NorvesLib::Debug::FrameStatsRecord* frame)
        {
            const int64_t startTicks = FrameTimeline::NowTicks();
            ReportHitch(hitch, frame, ComputeHitchSnapshotFrames(latestFrameNumber, hitch.FrameNumber));
            diagnosticTicks += FrameTimeline::NowTicks() - startTicks;
        };

        if (const auto* previous = m_FrameStatsHistory.GetNewest(); previous && previous->bFrameMsValid)
        {
            const auto result = m_HitchDetector.Evaluate({previous->FrameNumber, previous->FrameMs, previous->Flags,
                                                          previous->DiagnosticOverheadMs});
            if (result.bHitch)
            {
                if (m_PendingHitches.size() >= 8u)
                {
                    const auto& oldest = m_PendingHitches.front();
                    reportAndMeasure(oldest, m_FrameStatsHistory.FindFrame(oldest.FrameNumber));
                    m_PendingHitches.erase(m_PendingHitches.begin());
                }
                m_PendingHitches.push_back({previous->FrameNumber, previous->FrameMs,
                                            result.ThresholdMs, result.BaselineMedianMs});
            }
        }

        for (auto it = m_PendingHitches.begin(); it != m_PendingHitches.end();)
        {
            ++it->WaitedFrames;
            const auto* frame = m_FrameStatsHistory.FindFrame(it->FrameNumber);
            if (frame && frame->bHasRenderFrame && it->WaitedFrames < 30u)
            {
                const bool bWaitingForGPU = !frame->bGPUMsValid && m_RenderingCoordinator.IsGPUTimingRequested() &&
                                            SupportsGPUTimings();
                if (!frame->bRenderThreadMsValid || bWaitingForGPU)
                {
                    ++it;
                    continue;
                }
            }

            reportAndMeasure(*it, frame);
            it = m_PendingHitches.erase(it);
        }

        auto& record = m_FrameStatsHistory.PushFrame(frameNumber);
        record.DiagnosticOverheadMs = ticksToMs(diagnosticTicks);
        if (m_RecordedFrameCount < m_StartupSuppressionFrameCount)
        {
            record.Flags |= NorvesLib::Debug::FrameStatsFlags::SuppressStartup;
        }
        ++m_RecordedFrameCount;

        const RHI::VideoMemoryBudget budget = m_Device ? m_Device->GetVideoMemoryBudget() : RHI::VideoMemoryBudget{};
        auto& memory = m_VideoMemoryBreakdown;
        memory.bHeapValid = budget.bValid;
        memory.HeapUsageBytes = budget.bValid ? budget.UsageBytes : 0u;
        memory.HeapBudgetBytes = budget.bValid ? budget.BudgetBytes : 0u;
        record.VideoMemoryUsedBytes = memory.HeapUsageBytes;
        record.bVideoMemoryValid = memory.bHeapValid;
        if (memory.bHeapValid)
        {
            m_PerfBudgetChecker.UpdateVideoMemoryWarning(frameNumber, memory.HeapUsageBytes, memory.HeapBudgetBytes);
        }
        UpdateUnaccountedVideoMemory();
        m_PreviousFrameStartTicks = nowTicks;
        m_bFrameStatsOpen = true;
    }

    uint32_t RenderWorld::ComputeHitchSnapshotFrames(uint64_t latestFrameNumber, uint64_t hitchFrameNumber)
    {
        const uint64_t delay = latestFrameNumber > hitchFrameNumber ? latestFrameNumber - hitchFrameNumber : 0u;
        return 3u + static_cast<uint32_t>(std::min<uint64_t>(delay, NorvesLib::Debug::FrameTimelineDefaultFrameWindow - 3u));
    }

    void RenderWorld::ReportHitch(const PendingHitch& hitch, const NorvesLib::Debug::FrameStatsRecord* record,
                                  uint32_t snapshotFrames, bool bWaitForDumpSpace)
    {
        NorvesLib::Debug::HitchReport report;
        report.FrameNumber = hitch.FrameNumber;
        report.FrameMs = hitch.FrameMs;
        report.ThresholdMs = hitch.ThresholdMs;
        report.BaselineMedianMs = hitch.BaselineMedianMs;
        if (record)
        {
            report.GameThreadMs = record->GameThreadMs;
            report.bGameThreadMsValid = record->bGameThreadMsValid;
            report.RenderThreadMs = record->RenderThreadMs;
            report.bRenderThreadMsValid = record->bRenderThreadMsValid;
            report.GPUMs = record->GPUMs;
            report.bGPUMsValid = record->bGPUMsValid;
            report.Flags = record->Flags;
            if (!record->Passes.empty())
            {
                const auto longest = std::max_element(record->Passes.begin(), record->Passes.end(),
                    [](const auto& a, const auto& b) { return a.GPUMs < b.GPUMs; });
                if (const auto* name = m_FrameStatsHistory.FindPassName(longest->NameIndex))
                {
                    report.TopGPUPassName = *name;
                    report.TopGPUPassMs = longest->GPUMs;
                }
            }
        }

        auto& timeline = NorvesLib::Debug::StatsManager::Get().GetFrameTimeline();
        if (timeline.IsEnabled())
        {
            NorvesLib::Debug::FrameTimelineSnapshot snapshot;
            timeline.Snapshot(NorvesLib::Debug::FrameTimelineRange::LastFrames(snapshotFrames), snapshot);
            NorvesLib::Debug::CollectTopHitchScopes(snapshot, hitch.FrameNumber, 5u, report.TopScopes);
            if (m_HitchDumpWriter.IsRunning())
            {
                m_HitchDumpWriter.Enqueue(hitch.FrameNumber, std::move(snapshot), &report.DumpPath, bWaitForDumpSpace);
            }
        }
        NorvesLib::Debug::LogHitchReport(report);
        m_PerfReportRecorder.AddHitch(report);
    }

    void RenderWorld::AddFrameStatsFlags(uint32_t flags)
    {
        if (m_bFrameStatsOpen)
        {
            m_FrameStatsHistory.GetNewest()->Flags |= flags;
        }
    }

    void RenderWorld::EndFrameStats(float gameThreadMs, uint32_t flags)
    {
        if (!m_bFrameStatsOpen)
        {
            return;
        }

        auto* record = m_FrameStatsHistory.GetNewest();
        if (std::isfinite(gameThreadMs) && gameThreadMs >= 0.0f)
        {
            record->GameThreadMs = gameThreadMs;
            record->bGameThreadMsValid = true;
        }
        record->Flags |= flags;
        // ロード中の印はフレームの途中でも付くため、ここで開始時の使用量を判定に渡す。
        if (record->bVideoMemoryValid && (record->Flags & NorvesLib::Debug::FrameStatsFlags::SuppressMask) == 0u)
        {
            m_PerfBudgetChecker.AddVideoMemorySample(record->FrameNumber, record->VideoMemoryUsedBytes);
        }
    }

    NorvesLib::Debug::FrameStatsHistorySnapshot RenderWorld::GetFrameStatsSnapshot() const
    {
        NorvesLib::Debug::FrameStatsHistorySnapshot snapshot;
        m_FrameStatsHistory.BuildSnapshot(snapshot);
        return snapshot;
    }

    const NorvesLib::Debug::VideoMemoryBreakdown& RenderWorld::GetVideoMemoryBreakdown() const
    {
        return m_VideoMemoryBreakdown;
    }

    const NorvesLib::Debug::PerfBudgetChecker& RenderWorld::GetPerfBudgetChecker() const
    {
        return m_PerfBudgetChecker;
    }

    uint64_t RenderWorld::GetHitchCount() const
    {
        return m_HitchDetector.GetHitchCount();
    }

    void RenderWorld::UpdateUnaccountedVideoMemory()
    {
        auto& memory = m_VideoMemoryBreakdown;
        memory.bUnaccountedValid = m_bHasVideoMemoryPoolStats && memory.bHeapValid &&
                                   !memory.bNonPoolEstimated && memory.bTransientPoolValid;
        memory.UnaccountedBytes = memory.bUnaccountedValid && memory.NonPoolBytes > memory.TransientPoolBytes
            ? memory.NonPoolBytes - memory.TransientPoolBytes : 0u;
    }

    void RenderWorld::ProcessFrameBudgetSamples()
    {
        using NorvesLib::Debug::PerfBudgetItem;

        // 描画スレッドと GPU の結果は別々に遅れて届くため、各記録で未処理の組だけを渡す。
        const NorvesLib::Debug::FrameStatsRecord* latestCompleted = nullptr;
        const uint32_t count = m_FrameStatsHistory.GetCount();
        for (uint32_t index = 0u; index < count; ++index)
        {
            auto& record = m_FrameStatsHistory.GetFromOldest(index);
            if (!record.bFrameMsValid)
            {
                continue;
            }
            latestCompleted = &record;
            if ((record.Flags & NorvesLib::Debug::FrameStatsFlags::SuppressMask) != 0u)
            {
                record.bFrameBudgetProcessed = true;
                record.bRenderThreadBudgetProcessed = true;
                record.bGPUBudgetProcessed = true;
                continue;
            }

            const uint64_t frameNumber = record.FrameNumber;
            if (!record.bFrameBudgetProcessed)
            {
                const float adjustedMs = NorvesLib::Debug::FrameMsWithoutDiagnostics(record.FrameMs, record.DiagnosticOverheadMs);
                const float frameMs = std::max(adjustedMs, 0.0f);
                m_PerfBudgetChecker.AddSample(PerfBudgetItem::Frame, frameNumber, frameMs);
                m_PerfReportRecorder.AddFrameMs(frameMs);
                if (record.bGameThreadMsValid)
                {
                    m_PerfBudgetChecker.AddSample(PerfBudgetItem::GameThread, frameNumber, record.GameThreadMs);
                    m_PerfReportRecorder.AddGameThreadMs(record.GameThreadMs);
                }
                record.bFrameBudgetProcessed = true;
            }
            if (!record.bRenderThreadBudgetProcessed && record.bRenderThreadMsValid)
            {
                m_PerfBudgetChecker.AddSample(PerfBudgetItem::RenderThread, frameNumber, record.RenderThreadMs);
                m_PerfReportRecorder.AddRenderThreadMs(record.RenderThreadMs);
                record.bRenderThreadBudgetProcessed = true;
            }
            if (!record.bGPUBudgetProcessed && record.bGPUTimingsReceived)
            {
                if (record.bGPUMsValid)
                {
                    m_PerfBudgetChecker.AddSample(PerfBudgetItem::GPU, frameNumber, record.GPUMs);
                    m_PerfReportRecorder.AddGPUMs(record.GPUMs);
                }
                for (const auto& pass : record.Passes)
                {
                    if (const auto* name = m_FrameStatsHistory.FindPassName(pass.NameIndex))
                    {
                        m_PerfBudgetChecker.AddPassSample(*name, frameNumber, pass.GPUMs);
                        m_PerfReportRecorder.AddPassMs(*name, pass.GPUMs);
                    }
                }
                record.bGPUBudgetProcessed = true;
            }
        }
        if (latestCompleted)
        {
            m_PerfBudgetChecker.AdvanceToFrame(latestCompleted->FrameNumber);
        }
    }

    void RenderWorld::CollectCompletedFrameTimings()
    {
        Container::VariableArray<RenderPassGPUTiming> gpuTimings;
        uint64_t droppedGPUFrames = 0u;
        GPUTimingOverflowDrop overflowDrop;
        m_RenderingCoordinator.TryConsumeCompletedGPUTimings(gpuTimings, droppedGPUFrames, overflowDrop);

        using NorvesLib::Debug::FrameStatsRecord;
        // 今回初めて GPU 時間が入った記録を 1 件ずつ控える。進行中の 1 件も含む。
        constexpr uint32_t MaxUpdatedRecords = NorvesLib::Debug::FrameStatsHistoryCapacity + 1u;
        FrameStatsRecord* updatedRecords[MaxUpdatedRecords];
        uint32_t updatedCount = 0u;

        // 同じ描画番号の区間が続く間は、履歴にない場合も含めて検索結果を使い回す。
        const RenderPassGPUTiming* previousTiming = nullptr;
        FrameStatsRecord* record = nullptr;
        for (const RenderPassGPUTiming& timing : gpuTimings)
        {
            if (!timing.bValid || !std::isfinite(timing.DurationMs) || timing.DurationMs < 0.0f)
            {
                continue;
            }
            if (m_bFrameGPUTimeCollectionEnabled && timing.DurationMs > 0.0f && timing.PassName == FrameGPUScopeName)
            {
                constexpr size_t MaxFrameGPUTimes = 256;
                if (m_CompletedFrameGPUTimes.size() >= MaxFrameGPUTimes)
                {
                    m_CompletedFrameGPUTimes.pop_front();
                }
                m_CompletedFrameGPUTimes.push_back({timing.FrameNumber, timing.DurationMs});
            }
            if (!previousTiming || previousTiming->FrameNumber != timing.FrameNumber)
            {
                record = m_FrameStatsHistory.FindByRenderFrame(timing.FrameNumber);
                previousTiming = &timing;
            }
            if (!record || record->bGPUTimingsReceived)
            {
                continue;
            }

            const bool bHadGPUTimings = record->bGPUMsValid || !record->Passes.empty();
            if (timing.PassName == FrameGPUScopeName)
            {
                if (timing.DurationMs > 0.0f)
                {
                    record->GPUMs = timing.DurationMs;
                    record->bGPUMsValid = true;
                }
            }
            else
            {
                const uint32_t nameIndex = m_FrameStatsHistory.InternPassName(timing.PassName.c_str());
                m_FrameStatsHistory.AddPassSample(*record, nameIndex, timing.DurationMs);
            }

            if (!bHadGPUTimings && (record->bGPUMsValid || !record->Passes.empty()) && updatedCount < MaxUpdatedRecords)
            {
                updatedRecords[updatedCount++] = record;
            }
        }

        // 別のフレームの区間を挟んでも同じ回の分はすべて集計し、次の回から重複を除く。
        for (uint32_t index = 0u; index < updatedCount; ++index)
        {
            updatedRecords[index]->bGPUTimingsReceived = true;
        }

        const auto dropOldestUnreadFrame = [this]()
        {
            const uint64_t oldestFrameNumber = m_UnreadGPUTimings.front().FrameNumber;
            do
            {
                m_UnreadGPUTimings.pop_front();
            }
            while (!m_UnreadGPUTimings.empty() && m_UnreadGPUTimings.front().FrameNumber == oldestFrameNumber);
            ++m_UnreadDroppedGPUFrameCount;
        };

        // Mailbox が上限で外したフレーム以前の未読分は、履歴の破棄数に加えずに先に外す。
        while (overflowDrop.FrameCount > 0u && !m_UnreadGPUTimings.empty() &&
               m_UnreadGPUTimings.front().FrameNumber <= overflowDrop.NewestFrameNumber)
        {
            dropOldestUnreadFrame();
        }

        // 履歴に取り込めなかった区間も含め、回収したままの順序と内容で返す。
        for (auto& timing : gpuTimings)
        {
            m_UnreadGPUTimings.push_back(std::move(timing));
        }
        m_UnreadDroppedGPUFrameCount += droppedGPUFrames;

        // 同じフレームの区間がすべて揃ってから、先頭のフレーム単位で外す。
        while (m_UnreadGPUTimings.size() > MaximumPublishedGPUTimingSamples)
        {
            dropOldestUnreadFrame();
        }

        Container::VariableArray<RenderFrameCPUTiming> renderTimings;
        uint64_t droppedRenderFrames = 0u;
        m_RenderingCoordinator.TryConsumeCompletedRenderFrameCPUTimings(renderTimings, droppedRenderFrames);
        // RenderThread が描画完了順に追加する。履歴から外れたフレームでも最新の使用量を受け取る。
        if (!renderTimings.empty())
        {
            m_VideoMemoryBreakdown.TransientPoolBytes = renderTimings.back().TransientPoolBytes;
            m_VideoMemoryBreakdown.bTransientPoolValid = true;
            UpdateUnaccountedVideoMemory();
        }
        for (const RenderFrameCPUTiming& timing : renderTimings)
        {
            if (auto* renderRecord = m_FrameStatsHistory.FindByRenderFrame(timing.FrameNumber))
            {
                renderRecord->RenderThreadMs = timing.RenderThreadMs;
                renderRecord->DrawCallCount = timing.DrawCallCount;
                renderRecord->bRenderThreadMsValid = true;
            }
        }
        m_FrameStatsHistory.AddDroppedCounts(droppedGPUFrames, droppedRenderFrames);
    }
#endif

    bool RenderWorld::TryConsumeCompletedGPUTimings(
        Container::VariableArray<RenderPassGPUTiming>& outTimings,
        uint64_t& outDroppedFrameCount)
    {
        if (!m_bInitialized)
        {
            outTimings.clear();
            outDroppedFrameCount = 0u;
            return false;
        }

#if NORVES_ENABLE_STATS
        CollectCompletedFrameTimings();
        outTimings.clear();
        outTimings.reserve(m_UnreadGPUTimings.size());
        while (!m_UnreadGPUTimings.empty())
        {
            outTimings.push_back(std::move(m_UnreadGPUTimings.front()));
            m_UnreadGPUTimings.pop_front();
        }
        outDroppedFrameCount = m_UnreadDroppedGPUFrameCount;
        m_UnreadDroppedGPUFrameCount = 0u;
        return !outTimings.empty() || outDroppedFrameCount > 0u;
#else
        return m_RenderingCoordinator.TryConsumeCompletedGPUTimings(
            outTimings,
            outDroppedFrameCount);
#endif
    }

    bool RenderWorld::SupportsGPUTimings() const
    {
        return m_bInitialized && m_RenderingCoordinator.SupportsGPUTimings();
    }

    void RenderWorld::Resize(uint32_t width, uint32_t height)
    {
        if (width == 0 || height == 0)
        {
            return;
        }

        if (!m_bInitialized)
        {
            return;
        }

        const uint32_t currentWidth = m_PendingWidth.Load(std::memory_order_acquire);
        const uint32_t currentHeight = m_PendingHeight.Load(std::memory_order_acquire);
        const bool bResizePending = m_bResizePending.Load(std::memory_order_acquire);

        // 同サイズなら何もしない
        if (width == currentWidth && height == currentHeight && !bResizePending)
        {
            return;
        }

        LOG_INFO("RenderWorld::Resize(%u, %u) - queued for next BeginFrame", width, height);

        // BeginFrame冒頭で安全に適用できるよう保留にする
        m_PendingWidth.Store(width, std::memory_order_release);
        m_PendingHeight.Store(height, std::memory_order_release);
        m_bResizePending.Store(true, std::memory_order_release);
    }

    bool RenderWorld::RegisterRenderExtension(const RenderExtensionDesc& desc, const RenderExtensionFactory& factory)
    {
        auto* registry = GetRenderExtensionRegistry();
        if (!registry)
        {
            return false;
        }
        return registry->Register(desc, factory);
    }

    bool RenderWorld::UnregisterRenderExtension(const char* name)
    {
        auto* registry = GetRenderExtensionRegistry();
        if (!registry)
        {
            return false;
        }
        return registry->Unregister(name);
    }

    bool RenderWorld::SetRenderExtensionEnabled(const char* name, bool bEnabled)
    {
        auto* registry = GetRenderExtensionRegistry();
        if (!registry)
        {
            return false;
        }
        return registry->SetEnabled(name, bEnabled);
    }

    RenderExtensionRegistry* RenderWorld::GetRenderExtensionRegistry()
    {
        auto sceneView = m_RenderingCoordinator.GetMainSceneView();
        if (!sceneView)
        {
            NORVES_LOG_WARNING("Rendering", "主の SceneView が無いため描画拡張の登録表を取得できません");
            return nullptr;
        }
        return &sceneView->GetRenderExtensionRegistry();
    }

    bool RenderWorld::RegisterGBufferProgram(const GBufferProgramDesc& desc)
    {
        auto sceneView = m_RenderingCoordinator.GetMainSceneView();
        if (!sceneView)
        {
            NORVES_LOG_WARNING("Rendering", "主の SceneView が無いため GBuffer プログラムを登録できません");
            return false;
        }
        return sceneView->GetGBufferProgramRegistry().Register(desc);
    }

    bool RenderWorld::UnregisterGBufferProgram(const char* name)
    {
        auto sceneView = m_RenderingCoordinator.GetMainSceneView();
        if (!sceneView)
        {
            NORVES_LOG_WARNING("Rendering", "主の SceneView が無いため GBuffer プログラムの登録を解除できません");
            return false;
        }
        return sceneView->GetGBufferProgramRegistry().Unregister(name);
    }

    void RenderWorld::SetRenderScale(float renderScale)
    {
        renderScale = ClampRenderScale(renderScale);
        if (!m_bInitialized)
        {
            m_RenderScale = renderScale;
            m_RenderingCoordinator.SetRenderScale(renderScale);
            return;
        }

        // 同じ値かどうかは BeginFrame で反映済みの値とだけ比べる。
        // ここで直前の要求と比べると、反映済みの値に戻す最後の要求を捨ててしまう。
        m_RenderScale = renderScale;
        m_PendingRenderScale.Store(renderScale, std::memory_order_release);
        m_bRenderScalePending.Store(true, std::memory_order_release);
    }

    void RenderWorld::SetHdrPresentation(const HdrPresentationSettings &settings)
    {
        m_PendingHdrPresentation = settings;
        m_bHdrPresentationPending = true;
    }

    Container::VariableArray<RHI::PresentationSurfaceCandidate> RenderWorld::QueryPresentationSurfaces() const
    {
        if (!m_bInitialized)
        {
            return {};
        }

        // Screen が持つスワップチェーンは初期化から描画スレッドの停止まで同じオブジェクトを使う。
        const auto swapChain = m_RenderingCoordinator.GetScreen().GetSwapChain();
        if (!swapChain)
        {
            return {};
        }
        return swapChain->QueryPresentationSurfaces();
    }

    bool RenderWorld::IsRequestedSurfacePending() const
    {
        if (!m_bInitialized)
        {
            return false;
        }

        const auto swapChain = m_RenderingCoordinator.GetScreen().GetSwapChain();
        return swapChain && swapChain->IsRequestedSurfacePending();
    }

    void RenderWorld::SetVSync(bool bEnabled)
    {
        if (m_bVSyncEnabled == bEnabled)
        {
            return;
        }

        m_bVSyncEnabled = bEnabled;
        if (m_bInitialized)
        {
            m_bPendingVSync.Store(bEnabled, std::memory_order_release);
            m_bVSyncPending.Store(true, std::memory_order_release);
        }
    }

    void RenderWorld::SetDebugViewModeAll(DebugViewMode mode)
    {
        auto sceneView = m_RenderingCoordinator.GetMainSceneView();
        if (!sceneView)
        {
            return;
        }

        auto viewport = sceneView->GetMainViewport();
        if (!viewport)
        {
            return;
        }

        viewport->SetDebugViewMode(mode);
    }

    DebugViewMode RenderWorld::GetMainViewportDebugViewMode() const
    {
        auto sceneView = m_RenderingCoordinator.GetMainSceneView();
        if (!sceneView)
        {
            return DebugViewMode::Normal;
        }

        auto viewport = sceneView->GetMainViewport();
        if (!viewport)
        {
            return DebugViewMode::Normal;
        }

        return viewport->GetDebugViewMode();
    }

    DebugViewMode RenderWorld::CycleDebugViewMode()
    {
        const uint8_t count = static_cast<uint8_t>(DebugViewMode::Count);
        uint8_t next = static_cast<uint8_t>(GetMainViewportDebugViewMode());
        if (next >= count)
        {
            next = 0;
        }
        else
        {
            ++next;
            if (next >= count)
            {
                next = 0;
            }
        }

        const DebugViewMode mode = static_cast<DebugViewMode>(next);
        SetDebugViewModeAll(mode);
        return mode;
    }

} // namespace NorvesLib::Core::Rendering

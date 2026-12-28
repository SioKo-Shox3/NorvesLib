#include "Engine/ApplicationProcessor.h"
#include "Engine/FixedStepScheduler.h"
#include "Engine/SimulationPauseState.h"
#include "Engine/FrameClock.h"
#include "Engine/FramePacer.h"
#include "Ecs/EcsScheduler.h"
#include "Engine/Engine.h"
#include "Engine/NorvesEngine.h"
#include "Engine/ApplicationExitFramePolicy.h"
#include "Engine/FixedStepPolicy.h"
#include "Asset/AssetManifest.h"
#include "Asset/AssetFileReader.h"
#include "Boot/BootConfig.h"
#include "Application/IApplicationHandler.h"
#include "Application/IApplication.h"
#include "Application/IWindow.h"
#include "Platform/PlatformApplicationFactory.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformProcess.h"
#include "Rendering/FrameCaptureHdrWriter.h"
#include "Rendering/GpuParticle/GpuParticleSimulationPass.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/RenderingCoordinator.h"
#include "Rendering/SceneView.h"
#include "Rendering/IViewPass.h"
#include "Rendering/PathTracingExrOutput.h"
#include "Rendering/PathTracingPass.h"
#include "Rendering/PostProcessStack.h"
#include "Rendering/ToneMappingPass.h"
#include "Resource/FontAtlas.h"
#include "Module/ModuleRegistry.h"
#include "RHI/RHIDeviceFactory.h"
#include "RHI/RHIErrors.h"
#include "Input/InputReplaySession.h"
#include "Platform/PlatformInputDevices.h"
#include "Debug/DebugConfig.h"
#include "Debug/StartupProfile.h"
#include "Debug/Stats.h"
#include "Diagnostics/CrashBreadcrumbs.h"
#include "Diagnostics/CrashHandlers.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Debug/DebugVisDraw.h"
#include "Debug/DebugVisFlags.h"
#include "Diagnostics/DebugCrash.h"
#include "Rendering/CaptureSession.h"
#include "Rendering/DebugDrawQueue.h"
#endif
#include "Logging/LogMacros.h"
#include "Thread/JobSystem.h"
#include "Scripting/ScriptRuntime.h"
#include "FileStream/FileStream.h"
#include "stb_image_write.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <numeric>
#include <limits>

#ifdef _WIN32
#include <Windows.h>
#endif

using namespace NorvesLib::Core::Container;

namespace NorvesLib::RHI::Vulkan
{
    // 単発の提出（提出の後にキュー全体を待つ）の呼び出し元ごとの集計をログへ出す（定義は VulkanDevice.cpp。
    // Vulkan のデバイスだけが数える診断なので、IDevice の口にせず撮影の終わりの集計の行と一緒に呼ぶ）。
    void LogVulkanImmediateSubmitSummary();
}

namespace
{
    constexpr TCHAR kExitAfterFramesOption[] = TEXT("--exit-after-frames=");
    constexpr size_t kExitAfterFramesOptionLength = (sizeof(kExitAfterFramesOption) / sizeof(TCHAR)) - 1;
    constexpr TCHAR kRenderThreadOption[] = TEXT("--render-thread=");
    constexpr size_t kRenderThreadOptionLength = (sizeof(kRenderThreadOption) / sizeof(TCHAR)) - 1;
    constexpr TCHAR kEnableCanvasViewOption[] = TEXT("--enable-canvas-view");
    constexpr size_t kEnableCanvasViewOptionLength = (sizeof(kEnableCanvasViewOption) / sizeof(TCHAR)) - 1;
    constexpr TCHAR kDisableBoardInstanceBatchingOption[] = TEXT("--disable-board-instance-batching");
    constexpr size_t kDisableBoardInstanceBatchingOptionLength =
        (sizeof(kDisableBoardInstanceBatchingOption) / sizeof(TCHAR)) - 1;

    bool FailStartup(const char* reason)
    {
        NorvesLib::Core::Diagnostics::SetStartupFailureReason(reason);
        return false;
    }

    class ApplicationInitializeTransaction final
    {
    public:
        explicit ApplicationInitializeTransaction(NorvesLib::Core::Engine::ApplicationProcessor& processor)
            : m_Processor(processor)
        {
        }

        ~ApplicationInitializeTransaction()
        {
            if (!m_bCommitted)
            {
                try
                {
                    m_Processor.Shutdown();
                }
                catch (...)
                {
                    LOG_ERROR("ApplicationInitializeTransaction cleanup threw an exception");
                    std::abort();
                }
            }
        }

        void Commit()
        {
            m_bCommitted = true;
        }

    private:
        NorvesLib::Core::Engine::ApplicationProcessor& m_Processor;
        bool m_bCommitted = false;
    };

    struct ApplicationLifecycleState
    {
        NorvesLib::Core::Engine::ApplicationProcessor* Processor = nullptr;
        bool bJobSystem = false;
        bool bEngine = false;
        bool bSkeletalSession = false;
        bool bHandler = false;
        bool bPlatform = false;
        bool bWindow = false;
        bool bDevice = false;
        bool bRenderWorld = false;
        bool bWorld = false;
        bool bScriptRuntime = false;
        bool bHandlerInitialized = false;
        bool bPreShutdownPending = false;
        bool bShutdownPending = false;
        bool bGameMode = false;
        bool bModules = false;
        bool bRunning = false;
#if NORVES_ENABLE_STATS
        bool bDynamicResolutionWarningIssued = false;
#endif
    };

    ApplicationLifecycleState GApplicationLifecycleState;

    // 根拠のない仮のフレーム数。
    constexpr uint32_t kStartupWarmupFrameCount = 4u;
    // 根拠のない仮の間隔。Docs/Performance/ShaderStartup.md の記録を見て調整してよい。
    constexpr std::chrono::minutes kPipelineCacheSaveInterval{5};

    struct PipelineCacheRuntimeState
    {
#if NORVES_BUILD_DEVELOPMENT
        NorvesLib::RHI::PipelineCreationCounts CountsBeforeFirstVisibleFrame;
        NorvesLib::RHI::PipelineCreationCounts CountsAtFirstVisibleFrame;
        bool bCountsBeforeFirstVisibleFrameCaptured = false;
        bool bFirstVisibleFrameCaptured = false;
#endif
        std::chrono::steady_clock::time_point LastSaveTime;
    };

    PipelineCacheRuntimeState GPipelineCacheRuntimeState;

    uint64_t ParsePositiveFrameCount(const TCHAR *pValueText, bool &bValid)
    {
        bValid = false;

        if (!pValueText || pValueText[0] == TEXT('\0'))
        {
            return 0;
        }

        uint64_t value = 0;
        for (const TCHAR *pChar = pValueText; *pChar != TEXT('\0'); ++pChar)
        {
            if (*pChar < TEXT('0') || *pChar > TEXT('9'))
            {
                return 0;
            }

            const uint64_t digit = static_cast<uint64_t>(*pChar - TEXT('0'));
            if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10)
            {
                return 0;
            }

            value = value * 10 + digit;
        }

        if (value == 0)
        {
            return 0;
        }

        bValid = true;
        return value;
    }

    bool TryParseExitAfterFramesOption(const TCHAR *pText, uint64_t &outFrameCount, bool &bMatched)
    {
        outFrameCount = 0;
        bMatched = false;

        if (!pText)
        {
            return false;
        }

        // プレフィックスが一致するか確認
        for (size_t i = 0; i < kExitAfterFramesOptionLength; ++i)
        {
            if (pText[i] == TEXT('\0') || pText[i] != kExitAfterFramesOption[i])
            {
                return false;
            }
        }

        bMatched = true;
        bool bValid = false;
        const uint64_t parsedFrameCount = ParsePositiveFrameCount(
            pText + kExitAfterFramesOptionLength,
            bValid);
        if (!bValid)
        {
            return false;
        }

        outFrameCount = parsedFrameCount;
        return true;
    }

    bool TryParseRenderThreadOption(const TCHAR* pText, bool& bOutEnableMultiThreadedRendering, bool& bMatched)
    {
        bMatched = false;

        if (!pText)
        {
            return false;
        }

        for (size_t i = 0; i < kRenderThreadOptionLength; ++i)
        {
            if (pText[i] == TEXT('\0') || pText[i] != kRenderThreadOption[i])
            {
                return false;
            }
        }

        bMatched = true;
        const TCHAR* pValueText = pText + kRenderThreadOptionLength;
        if (pValueText[0] == TEXT('s') &&
            pValueText[1] == TEXT('t') &&
            pValueText[2] == TEXT('\0'))
        {
            bOutEnableMultiThreadedRendering = false;
            return true;
        }

        if (pValueText[0] == TEXT('m') &&
            pValueText[1] == TEXT('t') &&
            pValueText[2] == TEXT('\0'))
        {
            bOutEnableMultiThreadedRendering = true;
            return true;
        }

        return false;
    }

    bool IsEnableCanvasViewOption(const TCHAR* pText)
    {
        if (!pText)
        {
            return false;
        }

        for (size_t i = 0; i < kEnableCanvasViewOptionLength; ++i)
        {
            if (pText[i] == TEXT('\0') || pText[i] != kEnableCanvasViewOption[i])
            {
                return false;
            }
        }

        return pText[kEnableCanvasViewOptionLength] == TEXT('\0');
    }

    // RenderWorld の pre-device-teardown フックから呼ばれる。RenderThread 停止済み・
    // device 生存中の地点でモジュールを逆順 Shutdown→Uninstall する(MT use-after-free 回避)。
    // 関数ポインタ署名(void(*)(void*))に合わせた自由関数。context は未使用。
    void ShutdownModulesPreDeviceTeardown(void * /*context*/)
    {
        if (NorvesLib::Core::Engine::GEngine)
        {
            NorvesLib::Core::Module::GetModuleRegistry().ShutdownAll(*NorvesLib::Core::Engine::GEngine);
        }
    }

    // --renderer=raster|path-tracing。一致したがbMatchedだけ真で値が不正なら偽を返す。
    bool TryParseRendererOption(const String& argument,
                                NorvesLib::Core::Rendering::RenderingMainViewRenderer& outRenderer,
                                bool& bMatched)
    {
        const String prefix = TEXT("--renderer=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("raster"))
        {
            outRenderer = NorvesLib::Core::Rendering::RenderingMainViewRenderer::Raster;
            return true;
        }
        if (value == TEXT("path-tracing"))
        {
            outRenderer = NorvesLib::Core::Rendering::RenderingMainViewRenderer::PathTracing;
            return true;
        }
        return false;
    }

    // --path-tracing-samples-per-frame=N（1〜1024）
    bool TryParsePathTracingSamplesPerFrameOption(const String& argument, uint32_t& outSamples,
                                                  bool& bMatched)
    {
        const String prefix = TEXT("--path-tracing-samples-per-frame=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value.empty() || value.size() > 4u)
        {
            return false;
        }
        uint32_t parsed = 0u;
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            parsed = parsed * 10u + static_cast<uint32_t>(character - TEXT('0'));
        }
        if (parsed == 0u || parsed > 1024u)
        {
            return false;
        }
        outSamples = parsed;
        return true;
    }

    // --path-tracing-transport=full|direct|single-diffuse-bounce|two-diffuse-bounces
    bool TryParsePathTracingTransportOption(
        const String& argument,
        NorvesLib::Core::Rendering::PathTracingTransportScope& outScope,
        bool& bMatched)
    {
        const String prefix = TEXT("--path-tracing-transport=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("full"))
        {
            outScope = NorvesLib::Core::Rendering::PathTracingTransportScope::Full;
            return true;
        }
        if (value == TEXT("direct"))
        {
            outScope = NorvesLib::Core::Rendering::PathTracingTransportScope::DirectOnly;
            return true;
        }
        if (value == TEXT("single-diffuse-bounce"))
        {
            outScope = NorvesLib::Core::Rendering::PathTracingTransportScope::SingleDiffuseBounce;
            return true;
        }
        if (value == TEXT("two-diffuse-bounces"))
        {
            outScope = NorvesLib::Core::Rendering::PathTracingTransportScope::TwoDiffuseBounces;
            return true;
        }
        return false;
    }

    // --path-tracing-sample-batch=N（0〜255）
    bool TryParsePathTracingSampleBatchOption(const String& argument, uint32_t& outBatch, bool& bMatched)
    {
        const String prefix = TEXT("--path-tracing-sample-batch=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value.empty() || value.size() > 3u)
        {
            return false;
        }
        uint32_t parsed = 0u;
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            parsed = parsed * 10u + static_cast<uint32_t>(character - TEXT('0'));
        }
        if (parsed > 255u)
        {
            return false;
        }
        outBatch = parsed;
        return true;
    }

    // --path-tracing-pixel-sampling=box|center
    bool TryParsePathTracingPixelSamplingOption(
        const String& argument,
        NorvesLib::Core::Rendering::PathTracingPixelSampling& outSampling,
        bool& bMatched)
    {
        const String prefix = TEXT("--path-tracing-pixel-sampling=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("box"))
        {
            outSampling = NorvesLib::Core::Rendering::PathTracingPixelSampling::Box;
            return true;
        }
        if (value == TEXT("center"))
        {
            outSampling = NorvesLib::Core::Rendering::PathTracingPixelSampling::Center;
            return true;
        }
        return false;
    }

    // --path-tracing-debug-output=none|albedo|shading-normal|metallic-roughness|hit-distance|sun-visibility
    bool TryParsePathTracingDebugOutputOption(
        const String& argument,
        NorvesLib::Core::Rendering::PathTracingDebugOutput& outOutput,
        bool& bMatched)
    {
        const String prefix = TEXT("--path-tracing-debug-output=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        using NorvesLib::Core::Rendering::PathTracingDebugOutput;
        const String value = argument.substr(prefix.size());
        const struct
        {
            const TCHAR* Name;
            PathTracingDebugOutput Output;
        } choices[] = {{TEXT("none"), PathTracingDebugOutput::None},
                       {TEXT("albedo"), PathTracingDebugOutput::Albedo},
                       {TEXT("shading-normal"), PathTracingDebugOutput::ShadingNormal},
                       {TEXT("metallic-roughness"), PathTracingDebugOutput::MetallicRoughness},
                       {TEXT("hit-distance"), PathTracingDebugOutput::HitDistance},
                       {TEXT("sun-visibility"), PathTracingDebugOutput::SunVisibility}};
        for (const auto& choice : choices)
        {
            if (value == choice.Name)
            {
                outOutput = choice.Output;
                return true;
            }
        }
        return false;
    }

    // --raster-direct-brdf=neural|analytic
    bool TryParseRasterDirectBrdfOption(
        const String& argument,
        NorvesLib::Core::Rendering::RasterDirectBrdf& outBrdf,
        bool& bMatched)
    {
        const String prefix = TEXT("--raster-direct-brdf=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("neural"))
        {
            outBrdf = NorvesLib::Core::Rendering::RasterDirectBrdf::Neural;
            return true;
        }
        if (value == TEXT("analytic"))
        {
            outBrdf = NorvesLib::Core::Rendering::RasterDirectBrdf::Analytic;
            return true;
        }
        return false;
    }

    // --visibility-buffer=off|on|debug
    bool TryParseVisibilityBufferOption(
        const String& argument,
        NorvesLib::Core::Rendering::VisibilityBufferMode& outMode,
        bool& bMatched)
    {
        const String prefix = TEXT("--visibility-buffer=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("off"))
        {
            outMode = NorvesLib::Core::Rendering::VisibilityBufferMode::Off;
            return true;
        }
        if (value == TEXT("on"))
        {
            outMode = NorvesLib::Core::Rendering::VisibilityBufferMode::On;
            return true;
        }
        if (value == TEXT("debug"))
        {
            outMode = NorvesLib::Core::Rendering::VisibilityBufferMode::Debug;
            return true;
        }
        return false;
    }

    // --sw-raster=off|on
    bool TryParseSwRasterOption(
        const String& argument,
        NorvesLib::Core::Rendering::SwRasterMode& outMode,
        bool& bMatched)
    {
        const String prefix = TEXT("--sw-raster=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("off"))
        {
            outMode = NorvesLib::Core::Rendering::SwRasterMode::Off;
            return true;
        }
        if (value == TEXT("on"))
        {
            outMode = NorvesLib::Core::Rendering::SwRasterMode::On;
            return true;
        }
        return false;
    }

#if NORVES_BUILD_DEVELOPMENT
    void ParseSimulatedWindowEventFrame(const String& argument, const char* option, uint64_t& targetFrame)
    {
        const size_t length = std::strlen(option);
        if (argument.size() < length || !std::equal(option, option + length, argument.begin()))
        {
            return;
        }
        if (argument.size() > length && argument[length] != TEXT('='))
        {
            return;
        }
        bool valid = false;
        const uint64_t frame = ParsePositiveFrameCount(
            argument.size() > length ? argument.c_str() + length + 1 : nullptr, valid);
        if (valid)
        {
            targetFrame = frame;
        }
        else
        {
            LOG_WARNING("%s を無視しました。フレーム番号には正の整数を指定してください", option);
        }
    }

    // 復帰までの 60 フレームは仮値。目標を消費してから通知し、同じ出来事を二重に送らない。
    bool ConsumeSimulatedWindowEvent(uint64_t frame, uint64_t& target, const char* kind,
        uint64_t* recovery = nullptr, bool bLogEvent = true)
    {
        if (target == 0 || frame < target)
        {
            return false;
        }
        constexpr uint64_t recoveryDelay = 60;
        if (recovery && target <= std::numeric_limits<uint64_t>::max() - recoveryDelay)
        {
            *recovery = target + recoveryDelay;
        }
        target = 0;
        if (bLogEvent)
        {
            LOG_INFO("WINDOW_EVENT kind=%s source=simulated frame=%llu", kind, static_cast<unsigned long long>(frame));
        }
        return true;
    }

    // --depth-convention=reversed|standard: カメラの深度の規約（既定は逆 Z）
    bool TryParseDepthConventionOption(
        const String& argument,
        NorvesLib::Core::Rendering::DepthConventionMode& outMode,
        bool& bMatched)
    {
        const String prefix = TEXT("--depth-convention=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("reversed"))
        {
            outMode = NorvesLib::Core::Rendering::DepthConventionMode::Reversed;
            return true;
        }
        if (value == TEXT("standard"))
        {
            outMode = NorvesLib::Core::Rendering::DepthConventionMode::Standard;
            return true;
        }
        return false;
    }
#endif

    // --shadow-method=csm|vsm
    bool TryParseShadowMethodOption(
        const String& argument,
        NorvesLib::Core::Rendering::ShadowMethod& outMethod,
        bool& bMatched)
    {
        const String prefix = TEXT("--shadow-method=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("csm"))
        {
            outMethod = NorvesLib::Core::Rendering::ShadowMethod::Csm;
            return true;
        }
        if (value == TEXT("vsm"))
        {
            outMethod = NorvesLib::Core::Rendering::ShadowMethod::Vsm;
            return true;
        }
        return false;
    }

    // --point-shadow-method=cube|vsm
    bool TryParsePointShadowMethodOption(
        const String& argument,
        NorvesLib::Core::Rendering::PointShadowMethod& outMethod,
        bool& bMatched)
    {
        const String prefix = TEXT("--point-shadow-method=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("cube"))
        {
            outMethod = NorvesLib::Core::Rendering::PointShadowMethod::Cube;
            return true;
        }
        if (value == TEXT("vsm"))
        {
            outMethod = NorvesLib::Core::Rendering::PointShadowMethod::Vsm;
            return true;
        }
        return false;
    }

    // --job-workers=<n>: JobSystem のワーカー数（1 以上 256 以下の整数）
    bool TryParseJobWorkersOption(const String& argument, uint32_t& outWorkers, bool& bMatched)
    {
        const String prefix = TEXT("--job-workers=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value.empty() || value.size() > 3u)
        {
            return false;
        }
        uint32_t parsed = 0u;
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            parsed = parsed * 10u + static_cast<uint32_t>(character - TEXT('0'));
        }
        if (parsed == 0u || parsed > 256u)
        {
            return false;
        }
        outWorkers = parsed;
        return true;
    }

    bool TryParseAssetFallbackOption(
        const String& argument,
        NorvesLib::Core::Asset::AssetFallbackMode& outMode,
        bool& bMatched)
    {
        using NorvesLib::Core::Asset::AssetFallbackMode;
        const String prefix = TEXT("--asset-fallback=");
        bMatched = argument == TEXT("--asset-fallback") || argument.find(prefix) == 0;
        if (!bMatched || argument.size() <= prefix.size())
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("cooked-only"))
        {
            outMode = AssetFallbackMode::CookedOnly;
            return true;
        }
        if (value == TEXT("fail-on-cooked-failure"))
        {
            outMode = AssetFallbackMode::FailOnCookedFailure;
            return true;
        }
        if (value == TEXT("debug-allow-loose"))
        {
            outMode = AssetFallbackMode::DebugAllowLooseFallback;
            return true;
        }
        return false;
    }

    // --vsm-pool-pages=<n>: VSM の物理ページのプールのページの数（1 以上の整数。装置の上限へは VirtualShadowMapPass が締める）
    bool TryParseVsmPoolPagesOption(const String& argument, uint32_t& outPages, bool& bMatched)
    {
        const String prefix = TEXT("--vsm-pool-pages=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value.empty() || value.size() > 7u)
        {
            return false;
        }
        uint32_t parsed = 0u;
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            parsed = parsed * 10u + static_cast<uint32_t>(character - TEXT('0'));
        }
        if (parsed == 0u)
        {
            return false;
        }
        outPages = parsed;
        return true;
    }

    // --quality-tier=high|medium|low
    bool TryParseQualityTierOption(
        const String& argument,
        NorvesLib::Core::Rendering::QualityTier& outTier,
        bool& bMatched)
    {
        const String prefix = TEXT("--quality-tier=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        return NorvesLib::Core::Rendering::TryParseQualityTierName(value.c_str(), outTier);
    }

    // --tone-map=aces|aces20-lut
    bool TryParseToneMapOption(
        const String& argument,
        NorvesLib::Core::Rendering::ToneMappingOperator& outOperator,
        bool& bMatched)
    {
        const String prefix = TEXT("--tone-map=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("aces"))
        {
            outOperator = NorvesLib::Core::Rendering::ToneMappingOperator::ACES;
            return true;
        }
        if (value == TEXT("aces20-lut"))
        {
            outOperator = NorvesLib::Core::Rendering::ToneMappingOperator::Aces20Lut;
            return true;
        }
        return false;
    }

#if NORVES_ENABLE_STATS
    // --debug-overlay=<名前>[:rgb|heat|vector][:最小,最大]: 描画のグラフの名前つきテクスチャを全画面に重ねる（統計が有効な構成だけ）。
    // 値の解析は Rendering::ParseDebugOverlaySpec。不正なら false で、理由を outError に入れる。
    bool TryParseDebugOverlayOption(const String& argument,
                                    NorvesLib::Core::Rendering::DebugOverlaySelection& outSelection,
                                    String& outError,
                                    bool& bMatched)
    {
        const String prefix = TEXT("--debug-overlay=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        return NorvesLib::Core::Rendering::ParseDebugOverlaySpec(argument.substr(prefix.size()), outSelection, &outError);
    }
#endif

    // --capture-png=<path> を読む。値が空なら不正。
    bool TryParseCapturePngOption(const String& argument, String& outPath, bool& bMatched)
    {
        const String prefix = TEXT("--capture-png=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value.empty())
        {
            return false;
        }
        outPath = value;
        return true;
    }

    // --window-size=<幅>x<高さ>: ウィンドウとバックバッファの大きさ[px]。撮影の解像度の指定に使う。
    // 範囲は幅 64〜7680・高さ 64〜4320。範囲外・書式の不正は不正（false）で、呼び出し側が無視する。
    bool TryParseWindowSizeOption(const String& argument, int& outWidth, int& outHeight, bool& bMatched)
    {
        const String prefix = TEXT("--window-size=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        int numbers[2] = {0, 0};
        int numberIndex = 0;
        bool bHasDigit = false;
        for (size_t i = 0; i < value.size(); ++i)
        {
            const char ch = value[i];
            if (ch >= '0' && ch <= '9')
            {
                numbers[numberIndex] = numbers[numberIndex] * 10 + (ch - '0');
                bHasDigit = true;
                if (numbers[numberIndex] > 100000)
                {
                    return false;
                }
            }
            else if ((ch == 'x' || ch == 'X') && numberIndex == 0 && bHasDigit)
            {
                numberIndex = 1;
                bHasDigit = false;
            }
            else
            {
                return false;
            }
        }
        if (numberIndex != 1 || !bHasDigit || numbers[0] < 64 || numbers[0] > 7680 || numbers[1] < 64 ||
            numbers[1] > 4320)
        {
            return false;
        }
        outWidth = numbers[0];
        outHeight = numbers[1];
        return true;
    }

    // --fixed-frame-dt=<秒の小数か分数> を読み、有理数のナノ秒刻みへ変換する。
    bool TryParseFixedFrameDeltaOption(const String& argument, int64_t& outNumeratorNanoseconds,
        int64_t& outDenominator, bool& bMatched)
    {
        const String prefix = TEXT("--fixed-frame-dt=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        return NorvesLib::Core::Engine::TryParseFixedFrameDelta(
            value.c_str(), value.size(), outNumeratorNanoseconds, outDenominator);
    }

    // --capture-deterministic: 同じコードを2回撮ると一致する撮影（値を取らない。--capture-png と併せて使う）。
    bool IsCaptureDeterministicOption(const String& argument)
    {
        return argument == String(TEXT("--capture-deterministic"));
    }

    bool IsPipelineCacheOption(const String& argument)
    {
        return argument.find(TEXT("--pipeline-cache=")) == 0;
    }

    bool IsNoWarmupOption(const String& argument)
    {
        return argument == TEXT("--no-warmup");
    }

    // --capture-ui: --capture-png の撮影に画面空間の Canvas（製品の UI）を載せる（値を取らない）。
    bool IsCaptureUiOption(const String& argument)
    {
        return argument == String(TEXT("--capture-ui"));
    }

    // --capture-hdr: --capture-png と同じフレームのブルーム前のシーンの色を、PNG の横へ HDR として書く（値を取らない）。
    [[maybe_unused]] bool IsCaptureHdrOption(const String& argument)
    {
        return argument == String(TEXT("--capture-hdr"));
    }

    // --capture-aov: --capture-png と同じフレームの GBuffer の生の値を、PNG の横へ浮動小数の画像として書く（値を取らない）。
    [[maybe_unused]] bool IsCaptureAovOption(const String& argument)
    {
        return argument == String(TEXT("--capture-aov"));
    }

    // --window-background: ウィンドウを前面に出さず、フォーカスを奪わずに表示する（自動の検証の起動用。値を取らない）。
    bool IsWindowBackgroundOption(const String& argument)
    {
        return argument == String(TEXT("--window-background"));
    }

    // 撮影の終了条件（アセットが落ち着いてから描いたフレーム数）の既定値。時間方向に積む効果の収束を待つ。
    constexpr uint64_t kCapturePngDefaultSettledRenderedFrames = 60;
    // 撮影を要求してから結果が戻るまで待つ描画フレーム数の上限。超えたら失敗として終了する。
    constexpr uint64_t kCapturePngResultTimeoutRenderedFrames = 120;

    // 終了の前に GameThread と RenderThread の歩調の集計を 1 行出す（撮影・計測の照合用）。
    void LogFramePacing(const NorvesLib::Core::Rendering::RenderWorld& renderWorld)
    {
        const auto pacing = renderWorld.GetFramePacingStats();
        LOG_INFO("FRAME_PACING gt_frames=%llu rt_frames=%llu dropped=%llu pacing=%s",
                 static_cast<unsigned long long>(pacing.GameFrames),
                 static_cast<unsigned long long>(pacing.RenderFrames),
                 static_cast<unsigned long long>(pacing.Dropped),
                 pacing.bPacingEnabled ? "on" : "off");
        // 同じ時点で、フレームの途中の同期の単発提出（IMMEDIATE_SUBMIT）の呼び出し元ごとの集計も出す
        NorvesLib::RHI::Vulkan::LogVulkanImmediateSubmitSummary();
    }

    void AppendCapturePngBytes(void* pContext, void* pData, int byteCount)
    {
        auto* pBytes = static_cast<VariableArray<uint8_t>*>(pContext);
        if (!pBytes || !pData || byteCount <= 0)
        {
            return;
        }
        const uint8_t* pSource = static_cast<const uint8_t*>(pData);
        pBytes->insert(pBytes->end(), pSource, pSource + byteCount);
    }

    // BackBuffer の取得結果（表示用に符号化済みの8bit）を不透明のRGBA8 PNGとして保存する。
    bool SaveCapturedFramePng(const NorvesLib::Core::Rendering::CapturedFrame& frame, const String& path)
    {
        using NorvesLib::RHI::Format;
        if (!frame.IsSuccess() || frame.Width == 0 || frame.Height == 0 || frame.BytesPerPixel != 4)
        {
            return false;
        }
        bool bBgra = false;
        switch (frame.Format)
        {
        case Format::B8G8R8A8_UNORM:
        case Format::B8G8R8A8_SRGB:
            bBgra = true;
            break;
        case Format::R8G8B8A8_UNORM:
        case Format::R8G8B8A8_SRGB:
            break;
        default:
            return false;
        }
        const uint64_t tightRowPitch = static_cast<uint64_t>(frame.Width) * 4u;
        if (frame.RowPitchBytes < tightRowPitch ||
            frame.Pixels.size() < static_cast<size_t>(frame.RowPitchBytes) * frame.Height)
        {
            return false;
        }

        VariableArray<uint8_t> rgba(static_cast<size_t>(tightRowPitch) * frame.Height);
        for (uint32_t y = 0; y < frame.Height; ++y)
        {
            const uint8_t* pSourceRow = frame.Pixels.data() + static_cast<size_t>(frame.RowPitchBytes) * y;
            uint8_t* pDestRow = rgba.data() + static_cast<size_t>(tightRowPitch) * y;
            for (uint32_t x = 0; x < frame.Width; ++x)
            {
                const uint8_t* pSource = pSourceRow + x * 4u;
                uint8_t* pDest = pDestRow + x * 4u;
                pDest[0] = bBgra ? pSource[2] : pSource[0];
                pDest[1] = pSource[1];
                pDest[2] = bBgra ? pSource[0] : pSource[2];
                // スワップチェーンのアルファは表示に使われないため不透明にそろえる。
                pDest[3] = 255u;
            }
        }

        VariableArray<uint8_t> png;
        const int writeResult = stbi_write_png_to_func(
            AppendCapturePngBytes,
            &png,
            static_cast<int>(frame.Width),
            static_cast<int>(frame.Height),
            4,
            rgba.data(),
            static_cast<int>(tightRowPitch));
        if (writeResult == 0 || png.empty())
        {
            return false;
        }

        NorvesLib::FileStream::FileStreamUniquePtr stream = NorvesLib::FileStream::FileStream::CreateUnique(
            path, NorvesLib::FileStream::FileMode::Write, NorvesLib::FileStream::FileAccess::Write,
            NorvesLib::FileStream::FileShare::None);
        if (!stream)
        {
            return false;
        }
        if (stream->Write(png.data(), png.size()) != png.size())
        {
            return false;
        }
        stream->Flush();
        return true;
    }

    // 非負の10進数（例 2.8）か分数（例 1/24）を読む。分母は正でなければならない。
    bool TryParseNonNegativeRatio(const String& text, float& outValue,
                                  double maximum = std::numeric_limits<float>::max())
    {
        double parts[2] = {0.0, 1.0};
        uint32_t partIndex = 0u;
        bool bDigits = false;
        bool bDecimal = false;
        double decimalScale = 1.0;
        for (const auto character : text)
        {
            if (character >= TEXT('0') && character <= TEXT('9'))
            {
                const double digit = static_cast<double>(character - TEXT('0'));
                if (bDecimal)
                {
                    decimalScale *= 0.1;
                    parts[partIndex] += decimalScale * digit;
                }
                else
                {
                    parts[partIndex] = parts[partIndex] * 10.0 + digit;
                }
                bDigits = true;
            }
            else if (character == TEXT('.') && !bDecimal && bDigits)
            {
                bDecimal = true;
            }
            else if (character == TEXT('/') && partIndex == 0u && bDigits)
            {
                partIndex = 1u;
                parts[1] = 0.0;
                bDigits = false;
                bDecimal = false;
                decimalScale = 1.0;
            }
            else
            {
                return false;
            }
        }
        if (!bDigits || !(parts[1] > 0.0))
        {
            return false;
        }
        const double value = parts[0] / parts[1];
        if (!std::isfinite(value) || value > maximum)
        {
            return false;
        }
        outValue = static_cast<float>(value);
        return true;
    }

    // --dynamic-resolution-target-ms=<ms> は全ティアの目標 GPU 時間を上書きする。
    bool TryParseDynamicResolutionTargetOption(const String& argument, float& outTargetGpuMs, bool& bMatched)
    {
        const String prefix = TEXT("--dynamic-resolution-target-ms=");
        bMatched = argument.size() >= prefix.size() && argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        float value = 0.0f;
        if (!TryParseNonNegativeRatio(argument.substr(prefix.size()), value, 1000.0) || value <= 0.0f)
        {
            return false;
        }
        outTargetGpuMs = value;
        return true;
    }

    // --film-grain=強さ（sRGBの符号化値での標準偏差、0〜1。0でオフ）、--film-grain-seed=N（32 bit）
    bool TryParseFilmGrainOption(const String& argument, float& outStrength, uint32_t& outSeed, bool& bMatched)
    {
        const String seedPrefix = TEXT("--film-grain-seed=");
        if (argument.size() >= seedPrefix.size() && argument.substr(0, seedPrefix.size()) == seedPrefix)
        {
            bMatched = true;
            const String value = argument.substr(seedPrefix.size());
            if (value.empty() || value.size() > 10u)
            {
                return false;
            }
            uint64_t parsed = 0u;
            for (const auto character : value)
            {
                if (character < TEXT('0') || character > TEXT('9'))
                {
                    return false;
                }
                parsed = parsed * 10u + static_cast<uint64_t>(character - TEXT('0'));
            }
            if (parsed > UINT32_MAX)
            {
                return false;
            }
            outSeed = static_cast<uint32_t>(parsed);
            return true;
        }
        const String strengthPrefix = TEXT("--film-grain=");
        bMatched = argument.size() >= strengthPrefix.size() &&
                   argument.substr(0, strengthPrefix.size()) == strengthPrefix;
        if (!bMatched)
        {
            return false;
        }
        float strength = 0.0f;
        if (!TryParseNonNegativeRatio(argument.substr(strengthPrefix.size()), strength) || strength > 1.0f)
        {
            return false;
        }
        outStrength = strength;
        return true;
    }

    bool TryParseSeedOption(const String& argument, uint64_t& outSeed, bool& bMatched)
    {
        const String prefix = TEXT("--seed=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }

        const String value = argument.substr(prefix.size());
        if (value.empty())
        {
            return false;
        }

        uint64_t parsed = 0u;
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            const uint64_t digit = static_cast<uint64_t>(character - TEXT('0'));
            if (parsed > (UINT64_MAX - digit) / 10u)
            {
                return false;
            }
            parsed = parsed * 10u + digit;
        }

        outSeed = parsed;
        return true;
    }

    bool TryParseHdrOption(const String& argument, NorvesLib::Core::Engine::DisplayHdrMode& outMode, bool& bMatched)
    {
        using NorvesLib::Core::Engine::DisplayHdrMode;
        const String prefix = TEXT("--hdr=");
        bMatched = argument.size() >= prefix.size() && argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        if (value == TEXT("off"))
        {
            outMode = DisplayHdrMode::Off;
            return true;
        }
        if (value == TEXT("auto"))
        {
            outMode = DisplayHdrMode::Auto;
            return true;
        }
        if (value == TEXT("on"))
        {
            outMode = DisplayHdrMode::On;
            return true;
        }
        return false;
    }

    // --gpu=<0 以上の整数>（使う GPU の番号。物理デバイスの列挙の順）。範囲の外かは GPU を列挙するまで分からないので、ここでは見ない。
    bool TryParseGpuOption(const String& argument, int32_t& outIndex, bool& bMatched)
    {
        const String prefix = TEXT("--gpu=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }

        const String value = argument.substr(prefix.size());
        if (value.empty())
        {
            return false;
        }

        int32_t parsed = 0;
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            const int32_t digit = static_cast<int32_t>(character - TEXT('0'));
            if (parsed > (INT32_MAX - digit) / 10)
            {
                return false;
            }
            parsed = parsed * 10 + digit;
        }

        outIndex = parsed;
        return true;
    }

#if NORVES_BUILD_DEVELOPMENT
    bool TryParseVramBudgetMiBOption(const String& argument, uint32_t& outMiB, bool& bMatched)
    {
        const String prefix = TEXT("--vram-budget-mib=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }

        uint32_t parsed = 0;
        const String value = argument.substr(prefix.size());
        for (const auto character : value)
        {
            if (character < TEXT('0') || character > TEXT('9'))
            {
                return false;
            }
            const uint32_t digit = static_cast<uint32_t>(character - TEXT('0'));
            if (parsed > (UINT32_MAX - digit) / 10)
            {
                return false;
            }
            parsed = parsed * 10 + digit;
        }

        if (parsed == 0)
        {
            return false;
        }

        outMiB = parsed;
        return true;
    }

    void ApplyCapabilityOverrideFlag(const String& argument, NorvesLib::RHI::CapabilityOverrides& overrides)
    {
        if (argument == TEXT("--force-no-rt"))
        {
            overrides.bDisableRayTracing = true;
            LOG_INFO("ApplicationProcessor の起動引数 force_no_rt=1（RT の拡張を有効にしない）");
        }
        else if (argument == TEXT("--force-no-neural"))
        {
            overrides.bDisableCooperativeVector = true;
            LOG_INFO("ApplicationProcessor の起動引数 force_no_neural=1（協調ベクトルの拡張を有効にしない）");
        }
        else if (argument == TEXT("--force-no-mega-geometry"))
        {
            overrides.bDisableMegaGeometry = true;
            LOG_INFO("ApplicationProcessor の起動引数 force_no_mega_geometry=1（Mega Geometry の拡張を有効にしない）");
        }
    }

    bool IsRayTracingDisabledByEnvironment()
    {
        char* value = nullptr;
        size_t length = 0;
        const bool bDisabled = _dupenv_s(&value, &length, "NORVES_FORCE_NO_RT") == 0 &&
                               value != nullptr && value[0] == '1' && value[1] == '\0';
        std::free(value);
        return bDisabled;
    }
#endif

    // --sw-raster-max-px=<正の数>（ソフトウェアラスタへ振り分けるクラスタの画面上の半径（画素）のしきい値）
    bool TryParseSwRasterMaxPixelsOption(const String& argument, float& outMaxPixels, bool& bMatched)
    {
        const String prefix = TEXT("--sw-raster-max-px=");
        bMatched = argument.size() >= prefix.size() &&
                   argument.substr(0, prefix.size()) == prefix;
        if (!bMatched)
        {
            return false;
        }
        const String value = argument.substr(prefix.size());
        float parsed = 0.0f;
        if (!TryParseNonNegativeRatio(value, parsed) || !(parsed > 0.0f))
        {
            return false;
        }
        outMaxPixels = parsed;
        return true;
    }

    // 連番の1フレームを描くPTの経路の引数。どれかを指定すると連番の経路を有効にする。
    // --path-tracing-frame-duration=秒（正）、--path-tracing-shutter=秒（0以上）、
    // --path-tracing-aperture=f値（正）、--path-tracing-focus-distance=m（0はピンホール）
    bool TryParsePathTracingSequenceOption(
        const String& argument,
        NorvesLib::Core::Rendering::PathTracingSequenceFrameSettings& settings,
        bool& bMatched)
    {
        struct Choice
        {
            const TCHAR* Prefix;
            float NorvesLib::Core::Rendering::PathTracingSequenceFrameSettings::*Field;
            bool bAllowZero;
        };
        using NorvesLib::Core::Rendering::PathTracingSequenceFrameSettings;
        const Choice choices[] = {
            {TEXT("--path-tracing-frame-duration="), &PathTracingSequenceFrameSettings::FrameDuration, false},
            {TEXT("--path-tracing-shutter="), &PathTracingSequenceFrameSettings::ShutterDuration, true},
            {TEXT("--path-tracing-aperture="), &PathTracingSequenceFrameSettings::Aperture, false},
            {TEXT("--path-tracing-focus-distance="), &PathTracingSequenceFrameSettings::FocusDistance, true}};
        bMatched = false;
        for (const Choice& choice : choices)
        {
            const String prefix = choice.Prefix;
            if (argument.size() < prefix.size() || argument.substr(0, prefix.size()) != prefix)
            {
                continue;
            }
            bMatched = true;
            float value = 0.0f;
            if (!TryParseNonNegativeRatio(argument.substr(prefix.size()), value) ||
                (!choice.bAllowZero && value <= 0.0f))
            {
                return false;
            }
            settings.*(choice.Field) = value;
            settings.bEnabled = true;
            return true;
        }
        return false;
    }

    // メインSceneViewのPathTracingPassへ連番の経路を設定する。
    // 初期化中（最初のFramePacketがRenderThreadへ渡る前）にだけ呼ぶ。
    bool ApplyMainViewPathTracingSequenceFrame(
        NorvesLib::Core::Rendering::SceneView* sceneView,
        const NorvesLib::Core::Rendering::PathTracingSequenceFrameSettings& settings)
    {
        if (!sceneView)
        {
            return false;
        }
        NorvesLib::Core::Rendering::IViewPass* pass = sceneView->FindPass("PathTracingPass");
        if (!pass)
        {
            return false;
        }
        // GetName() が "PathTracingPass" を返すのは PathTracingPass だけ
        static_cast<NorvesLib::Core::Rendering::PathTracingPass*>(pass)->SetSequenceFrame(settings);
        return true;
    }

    // メインSceneViewのToneMappingPass。無ければnullptr。
    NorvesLib::Core::Rendering::ToneMappingPass* FindMainViewToneMappingPass(
        NorvesLib::Core::Rendering::SceneView* sceneView)
    {
        if (!sceneView)
        {
            return nullptr;
        }
        NorvesLib::Core::Rendering::PostProcessStack* postProcessStack = sceneView->GetPostProcessStack();
        if (!postProcessStack)
        {
            return nullptr;
        }
        NorvesLib::Core::Rendering::IViewPass* pass = postProcessStack->GetPass("ToneMappingPass");
        // GetName() が "ToneMappingPass" を返すのは ToneMappingPass だけ
        return pass ? static_cast<NorvesLib::Core::Rendering::ToneMappingPass*>(pass) : nullptr;
    }

    // メインSceneViewのToneMappingPassへ演算子を設定する。
    // 初期化中（最初のFramePacketがRenderThreadへ渡る前）にだけ呼ぶ。
    bool ApplyMainViewToneMapOperator(NorvesLib::Core::Rendering::SceneView* sceneView,
                                      NorvesLib::Core::Rendering::ToneMappingOperator toneMapOperator)
    {
        NorvesLib::Core::Rendering::ToneMappingPass* pass = FindMainViewToneMappingPass(sceneView);
        if (!pass)
        {
            return false;
        }
        pass->SetOperator(toneMapOperator);
        return true;
    }

    // メインSceneViewのToneMappingPassへフィルムグレインを設定する。初期化中にだけ呼ぶ。
    bool ApplyMainViewFilmGrain(NorvesLib::Core::Rendering::SceneView* sceneView, float strength, uint32_t seed)
    {
        NorvesLib::Core::Rendering::ToneMappingPass* pass = FindMainViewToneMappingPass(sceneView);
        if (!pass)
        {
            return false;
        }
        pass->SetFilmGrain(strength, seed);
        return true;
    }

    bool IsDisableBoardInstanceBatchingOption(const TCHAR* pText)
    {
        if (!pText)
        {
            return false;
        }

        for (size_t i = 0; i < kDisableBoardInstanceBatchingOptionLength; ++i)
        {
            if (pText[i] == TEXT('\0') || pText[i] != kDisableBoardInstanceBatchingOption[i])
            {
                return false;
            }
        }

        return pText[kDisableBoardInstanceBatchingOptionLength] == TEXT('\0');
    }
} // namespace

namespace NorvesLib::Core::Engine
{

    // シングルトンインスタンス
    static ApplicationProcessor *s_Instance = nullptr;

    ApplicationProcessor::ApplicationProcessor()
        : m_FixedStepScheduler(Container::MakeUnique<FixedStepScheduler>()),
          m_FrameClock(Container::MakeUnique<FrameClock>()),
          m_FramePacer(Container::MakeUnique<FramePacer>())
    {
    }

    ApplicationProcessor::~ApplicationProcessor() { DisconnectInputWindow(); }

    ApplicationProcessor &ApplicationProcessor::GetInstance()
    {
        if (!s_Instance)
        {
            s_Instance = new ApplicationProcessor();
        }
        return *s_Instance;
    }

    void ApplicationProcessor::DestroyInstance()
    {
        ApplicationProcessor* pInstance = s_Instance;
        s_Instance = nullptr;
        delete pInstance;
    }

    static bool CreateConfiguredMainWindow(const Boot::BootConfig& config, const DisplaySettings& display,
                                           bool bWindowBackground, bool bFitToWorkArea);

    static DisplaySettings GetBootDisplaySettings(const Boot::BootConfig& config)
    {
        DisplaySettings display = config.Display;
        if (config.bFullscreen)
        {
            display.Mode = WindowMode::Borderless;
            LOG_INFO("BOOT_DISPLAY_FULLSCREEN mode=borderless 起動設定の bFullscreen により表示モードをボーダレスに変更した");
        }
        return display;
    }

    bool ApplicationProcessor::Initialize(const Boot::BootConfig &config) try
    {
        LOG_INFO("ApplicationProcessor::Initialize() - Starting initialization");
#if NORVES_ENABLE_STATS
        // Tick を回すこのスレッドを、タイムラインで GameThread と呼ぶ
        Debug::StatsManager::Get().GetFrameTimeline().SetCurrentThreadName("GameThread");
#endif
        // active sessionを初期化receiptの上書きで失わない。
        if (NorvesLib::Core::GEngine.GetSkeletalAssetSession().IsActive())
        {
            NORVES_LOG_ERROR("SkeletalAssets", "実行中の骨格sessionがあるため再初期化を拒否します");
            return FailStartup("skeletal_session_already_active");
        }
        // 再初期化時に前回の記録・再生を引き継がない。
        m_InputReplaySession.reset();
        uint32_t fixedRate = config.FixedUpdateRateHz;
        for (const auto& argument : config.Arguments)
        {
            if (ParseFixedUpdateRateArgument(argument.c_str(),fixedRate)==FixedUpdateArgumentResult::Invalid)
            { LOG_ERROR("固定更新の起動引数には60または120を指定してください");return FailStartup("invalid_fixed_update_rate_argument"); }
        }
        uint32_t jobWorkerCount = 0u;
        for (const auto& argument : config.Arguments)
        {
            bool bMatchedJobWorkers = false;
            if (!TryParseJobWorkersOption(argument, jobWorkerCount, bMatchedJobWorkers) && bMatchedJobWorkers)
            {
                LOG_ERROR("ApplicationProcessor の起動引数 --job-workers の値が不正です: 1 以上 256 以下の整数にしてください");
                return FailStartup("invalid_job_workers_argument");
            }
        }
        Asset::AssetFallbackPolicy assetPolicy = Asset::GetDefaultAssetFallbackPolicy();
        Asset::AssetFallbackMode requestedMode = assetPolicy.Mode;
        bool bUseAssetArgument = false;
        for (const auto& argument : config.Arguments)
        {
            bool bMatched = false;
            if (TryParseAssetFallbackOption(argument, requestedMode, bMatched))
            {
                bUseAssetArgument = true;
            }
            else if (bMatched)
            {
                constexpr const char* message = "--asset-fallback には cooked-only、fail-on-cooked-failure、"
                                                "debug-allow-loose のいずれかを指定してください。";
#if NORVES_ENABLE_LOGGING
                LOG_ERROR("%s", message);
#else
                std::fputs(message, stderr);
                std::fputc('\n', stderr);
#endif
                return FailStartup("invalid_asset_fallback_argument");
            }
        }
        if (bUseAssetArgument)
        {
#if defined(NORVES_BUILD_DISTRIBUTION) && NORVES_BUILD_DISTRIBUTION
            constexpr const char* message = "配布版では --asset-fallback を無視し、クック済みの資産だけを読み込みます。";
#if NORVES_ENABLE_LOGGING
            LOG_WARNING("%s", message);
#else
            std::fputs(message, stderr);
            std::fputc('\n', stderr);
#endif
            bUseAssetArgument = false;
#else
            assetPolicy = {requestedMode, true};
#endif
        }
        NorvesLib::Core::GEngine.SetAssetFallbackPolicy(assetPolicy);
#if NORVES_ENABLE_LOGGING
        const char* assetModeName = assetPolicy.Mode == Asset::AssetFallbackMode::CookedOnly ? "cooked-only" :
                                    assetPolicy.Mode == Asset::AssetFallbackMode::DebugAllowLooseFallback ? "debug-allow-loose" :
                                    "fail-on-cooked-failure";
        LOG_INFO("ASSET_FALLBACK mode=%s source=%s", assetModeName, bUseAssetArgument ? "argument" : "default");
#endif
        if (!m_FixedStepScheduler->SetRate(fixedRate))
        { LOG_ERROR("固定更新の設定が不正か、既に実行中です");return FailStartup("fixed_update_rate_set_failed"); }
        GApplicationLifecycleState = {};
        GPipelineCacheRuntimeState = {};
        m_FatalErrorSnapshot = {};
        m_bHasFatalErrorSnapshot = false;
        m_bDeviceLostAwaitingReport = false;
        GApplicationLifecycleState.Processor = this;
        ApplicationInitializeTransaction transaction(*this);

        // JobSystemを初期化（ワーカースレッドの起動）
        GApplicationLifecycleState.bJobSystem = true;
        Thread::JobSystem::Get().Initialize(jobWorkerCount);
        LOG_INFO("JobSystem を初期化しました: ワーカー %zu 本",
                 Thread::JobSystem::Get().GetWorkerThreadCount());

        // GEngineを作成
        if (!CreateEngine())
        {
            LOG_ERROR("Failed to create engine");
            return FailStartup("engine_create_failed");
        }
        GApplicationLifecycleState.bEngine = true;
#if NORVES_ENABLE_STARTUP_PROFILE
        const String startupProfilePrefix = TEXT("--startup-profile=");
        for (const String& argument : config.Arguments)
        {
            if (argument.find(startupProfilePrefix) != 0)
            {
                continue;
            }
            if (argument.size() == startupProfilePrefix.size())
            {
                LOG_WARNING("--startup-profile= の出力先が空なので、この指定を無視します。");
                continue;
            }
            GEngine->GetStartupProfile().SetOutputPath(argument.substr(startupProfilePrefix.size()));
        }
#endif
        GApplicationLifecycleState.bSkeletalSession = true;
        if (NorvesLib::Core::GEngine.GetSkeletalAssetSession().Begin(
                NorvesLib::Core::GEngine.GetResourceRegistry(), Thread::JobSystem::Get(),
                Thread::Thread::GetCurrentThreadId()) != SkeletalRuntimeStatus::Success)
        {
            NORVES_LOG_ERROR("SkeletalAssets", "owner骨格sessionの開始に失敗しました");
            return FailStartup("skeletal_session_begin_failed");
        }

        m_bPauseOnFocusLoss = config.Display.bPauseOnFocusLoss;
        const double forceExitNanoseconds = std::fmax(0.0, config.CloseRequestForceExitSeconds) * 1.0e9;
        m_CloseRequestForceExitNanoseconds = forceExitNanoseconds >= static_cast<double>(INT64_MAX)
            ? INT64_MAX : static_cast<int64_t>(std::ceil(forceExitNanoseconds));

        // ApplicationHandlerを作成
        if (config.CreateHandler)
        {
            auto handler = config.CreateHandler();
            if (!handler)
            {
                LOG_ERROR("Failed to create application handler");
                return FailStartup("application_handler_create_failed");
            }
            GEngine->SetApplicationHandler(handler);
            GApplicationLifecycleState.bHandler = true;
            LOG_INFO("Application handler created successfully");
        }
        else
        {
            LOG_ERROR("No handler creator specified in BootConfig");
            return FailStartup("application_handler_creator_missing");
        }

        // コマンドライン引数を config.Arguments から取得してパース
        m_ExitAfterFrames = 0;
        m_ExitAfterRenderedFrames = 0;
        m_AssetSettleRenderedBaseline = 0;
        m_bWaitForAssetSettle = false;
        m_bObservedPendingAssets = false;
        m_bAssetSettleBaselineLatched = false;
        m_CapturePngPath = {};
        m_CaptureRequestedRenderedFrame = 0;
        m_bCaptureRequested = false;
        m_bCaptureHdr = false;
        m_bCaptureAov = false;
        m_CaptureAovExport = {};
        // --capture-aov のパスは、1 視点の撮影（--capture-png）でも Game の複数視点の撮影でも足す
        bool bCaptureAovPass = false;
        // 書き出しの引数を 1 つでも読んだかを、--capture-aov が無いときの警告に使う
        bool bAovExportArgumentSeen = false;
        Detail::ExitFrameOptionsAccumulator exitFrameOptions{};
        bool bEnableMultiThreadedRendering = config.bEnableMultiThreadedRendering;
        bool bCaptureDeterministic = false;
        bool bCaptureSessionEnabled = false;
#if NORVES_BUILD_DEVELOPMENT
        const String captureSessionPrefix = TEXT("--capture-session=");
        String captureSessionPath;
        bool bWindowSizeSpecified = false;
#endif
        m_FixedFrameClock.Disable();
        bool bFixedFrameDelta = false;
        bool bFixedFrameDeltaFromReplay = false;
        int64_t fixedFrameNumeratorNanoseconds = 0;
        int64_t fixedFrameDenominator = 1;
        bool bCaptureUi = false;
        bool bEnableCanvasView = config.bEnableCanvasView;
        bool bBoardInstanceBatchingEnabled = true;
        bool bPipelineCacheEnabled = true;
        bool bSkipWarmup = false;
        Rendering::RenderingMainViewRenderer mainViewRenderer = Rendering::RenderingMainViewRenderer::Raster;
        uint32_t pathTracingSamplesPerFrame = 1u;
        Rendering::PathTracingTransportScope pathTracingTransport =
            Rendering::PathTracingTransportScope::Full;
        Rendering::PathTracingPixelSampling pathTracingPixelSampling =
            Rendering::PathTracingPixelSampling::Box;
        uint32_t pathTracingSampleBatch = 0u;
        Rendering::PathTracingDebugOutput pathTracingDebugOutput =
            Rendering::PathTracingDebugOutput::None;
        Rendering::RasterDirectBrdf rasterDirectBrdf = Rendering::RasterDirectBrdf::Analytic;
        Rendering::VisibilityBufferMode visibilityBufferMode = Rendering::VisibilityBufferMode::On;
        Rendering::SwRasterMode swRasterMode = Rendering::SwRasterMode::On;
        float swRasterMaxPixels = Rendering::DefaultSwRasterMaxPixels;
        bool bShadowProbe = false;
        bool bShadowProbePointOnly = false;
#if NORVES_BUILD_DEVELOPMENT
        m_SimulateFocusLossFrame = 0;
        m_SimulateFocusGainFrame = 0;
        m_SimulateMinimizeFrame = 0;
        m_SimulateRestoreFrame = 0;
        m_SimulateCloseRequestFrame = 0;
        Rendering::DepthConventionMode depthConventionMode = Rendering::DepthConventionMode::Reversed;
        bool bInvalidDepthConvention = false;
#endif
        // 既定は BootConfig の値（Game は VSM、検証アプリは CSM）。--shadow-method で上書きする
        Rendering::ShadowMethod shadowMethod = config.DefaultSunShadowMethod;
        bool bInvalidShadowMethod = false;
        // 既定は BootConfig の値（Game は VSM、検証アプリはキューブ）。--point-shadow-method で上書きする
        Rendering::PointShadowMethod pointShadowMethod = config.DefaultPointShadowMethod;
        bool bInvalidPointShadowMethod = false;
        uint32_t vsmPoolPages = 0u;
        bool bInvalidVsmPoolPages = false;
        Rendering::QualityTier qualityTier = Rendering::QualityTier::High;
        bool bInvalidQualityTier = false;
        float dynamicResolutionTargetMs = 0.0f;
        bool bInvalidDynamicResolutionTarget = false;
        Rendering::ToneMappingOperator toneMapOperator = Rendering::ToneMappingOperator::ACES;
        bool bToneMapOperatorRequested = false;
        float filmGrainStrength = 0.0f;
        uint32_t filmGrainSeed = 0u;
        bool bFilmGrainRequested = false;
#if NORVES_ENABLE_STATS
        Rendering::DebugOverlaySelection debugOverlaySelection;
        bool bDebugOverlayRequested = false;
#endif
        Rendering::PathTracingSequenceFrameSettings pathTracingSequenceFrame;
        const VariableArray<String> &args = config.Arguments;
        // 撮影の起動（--capture-*）では、デバッグの線と文字を抑止する
        bool bCaptureLaunch = false;
        {
            const String capturePrefix = TEXT("--capture-");
            bool bDebugDrawTestLines = false;
            for (const String& argument : args)
            {
                if (argument.size() >= capturePrefix.size() &&
                    argument.substr(0, capturePrefix.size()) == capturePrefix)
                {
                    bCaptureLaunch = true;
                }
                // 撮影で箱の線を確認できるように、ここで Game の起動引数も照合する
                else if (argument == TEXT("--debug-draw-test-lines"))
                {
                    bDebugDrawTestLines = true;
                }
            }

            const bool bSuppressDebugDraw = bCaptureLaunch && !bDebugDrawTestLines;
            NorvesLib::Core::GEngine.GetDebugDraw().SetSuppressed(bSuppressDebugDraw);
            if (bSuppressDebugDraw)
            {
                LOG_INFO("撮影の起動なのでデバッグの線と文字を出さない");
            }
            else if (bCaptureLaunch)
            {
                LOG_INFO("--debug-draw-test-lines が指定されたので撮影でもデバッグの線と文字の抑止を解除する");
            }
        }

        DisplaySettings display = GetBootDisplaySettings(config);
        if (!bCaptureLaunch && config.LoadDisplaySettings)
        {
            config.LoadDisplaySettings(display);
            LOG_INFO("表示設定の読み込み関数を呼び出した mode=%s width=%d height=%d",
                     display.Mode == WindowMode::Borderless ? "borderless" : "windowed",
                     display.ClientWidth, display.ClientHeight);
        }
        int windowWidth = display.ClientWidth;
        int windowHeight = display.ClientHeight;
        bool bFixedWindowSize = bCaptureLaunch;
        bool bWindowBackground = config.bWindowBackground;
        if (bEnableCanvasView)
        {
            LOG_INFO("ApplicationProcessor boot option enable_canvas_view=true");
        }
        Input::InputReplayLaunchOptions replayOptions;
        uint64_t masterSeed = 0u;
        bool bSeedFromArgument = false;
        // 使う GPU の番号。-1 は自動（最後に現れた --gpu= が効く）。
        int32_t preferredGpu = -1;
#if NORVES_BUILD_DEVELOPMENT
        RHI::CapabilityOverrides capabilityOverrides;
#endif
        for (size_t i = 0; i < args.size(); ++i)
        {
            if (Input::TryParseInputReplayLaunchOption(args[i], replayOptions))
            {
                continue;
            }

            bool bMatchedSeed = false;
            const bool bParsedSeed = TryParseSeedOption(args[i], masterSeed, bMatchedSeed);
            if (bMatchedSeed)
            {
                bSeedFromArgument = bParsedSeed;
                if (!bParsedSeed)
                {
                    LOG_WARNING("ApplicationProcessor の起動引数 --seed を無視します。uint64 の範囲の10進整数を指定してください");
                }
            }

            bool bMatchedHdr = false;
            DisplayHdrMode hdrMode = DisplayHdrMode::Off;
            if (TryParseHdrOption(args[i], hdrMode, bMatchedHdr))
            {
                GEngine->SetStartupHdrOverride(hdrMode);
            }
            else if (bMatchedHdr)
            {
                LOG_WARNING("ApplicationProcessor の起動引数 --hdr を無視します。off、auto、on のいずれかを指定してください");
            }

            bool bMatchedGpu = false;
            int32_t parsedGpu = -1;
            const bool bParsedGpu = TryParseGpuOption(args[i], parsedGpu, bMatchedGpu);
            if (bMatchedGpu)
            {
                if (bParsedGpu)
                {
                    preferredGpu = parsedGpu;
                    LOG_INFO("ApplicationProcessor の起動引数 gpu=%d（使う GPU の番号）", preferredGpu);
                }
                else
                {
                    preferredGpu = -1;
                    LOG_WARNING("ApplicationProcessor の起動引数 --gpu を無視します。0 以上の整数（GPU の番号）を指定してください");
                }
            }

#if NORVES_BUILD_DEVELOPMENT
            ApplyCapabilityOverrideFlag(args[i], capabilityOverrides);

            bool bMatchedVramBudget = false;
            uint32_t parsedVramBudgetMiB = 0;
            if (TryParseVramBudgetMiBOption(args[i], parsedVramBudgetMiB, bMatchedVramBudget))
            {
                capabilityOverrides.VramBudgetMiB = parsedVramBudgetMiB;
                LOG_INFO("ApplicationProcessor の起動引数 vram_budget_mib=%u（VRAM の見かけの上限）",
                         capabilityOverrides.VramBudgetMiB);
            }
            else if (bMatchedVramBudget)
            {
                capabilityOverrides.VramBudgetMiB = 0;
                LOG_WARNING("ApplicationProcessor の起動引数 --vram-budget-mib を無視します。1 以上の整数（MiB）を指定してください");
            }
#endif

#if NORVES_BUILD_DEVELOPMENT
            ParseSimulatedWindowEventFrame(args[i], "--simulate-focus-loss-at-frame", m_SimulateFocusLossFrame);
            ParseSimulatedWindowEventFrame(args[i], "--simulate-minimize-at-frame", m_SimulateMinimizeFrame);
            ParseSimulatedWindowEventFrame(args[i], "--simulate-close-request-at-frame", m_SimulateCloseRequestFrame);
#endif
            bool bParsedMultiThreadedRendering = false;
            bool bMatchedRenderThread = false;
            const Detail::ExitFrameArgumentResult exitFrameArgument =
                Detail::AccumulateExitFrameArgument(exitFrameOptions, args[i].c_str());
            if (exitFrameArgument.Kind == Detail::ExitFrameArgumentKind::LegacyValid)
            {
                LOG_INFO("ApplicationProcessor runtime option exit_after_frames=%llu",
                         static_cast<unsigned long long>(exitFrameArgument.Value));
            }
            else if (exitFrameArgument.Kind == Detail::ExitFrameArgumentKind::LegacyInvalid)
            {
                LOG_WARNING("ApplicationProcessor runtime option --exit-after-frames ignored: value must be a positive integer");
            }
            else if (exitFrameArgument.Kind == Detail::ExitFrameArgumentKind::RenderedValid)
            {
                LOG_INFO("ApplicationProcessor runtime option exit_after_rendered_frames=%llu",
                         static_cast<unsigned long long>(exitFrameArgument.Value));
            }
            else if (exitFrameArgument.Kind == Detail::ExitFrameArgumentKind::RenderedInvalid)
            {
                LOG_WARNING("ApplicationProcessor runtime option --exit-after-rendered-frames ignored: value must be a positive integer");
            }

            if (TryParseRenderThreadOption(args[i].c_str(), bParsedMultiThreadedRendering, bMatchedRenderThread))
            {
                bEnableMultiThreadedRendering = bParsedMultiThreadedRendering;
                LOG_INFO("ApplicationProcessor runtime option render_thread=%s",
                         bEnableMultiThreadedRendering ? "mt" : "st");
            }
            else if (bMatchedRenderThread)
            {
                LOG_WARNING("ApplicationProcessor runtime option --render-thread ignored: value must be 'st' or 'mt'; current setting remains %s",
                            bEnableMultiThreadedRendering ? "mt" : "st");
            }

            if (IsEnableCanvasViewOption(args[i].c_str()))
            {
                bEnableCanvasView = true;
                LOG_INFO("ApplicationProcessor runtime option enable_canvas_view=true");
            }

            if (IsDisableBoardInstanceBatchingOption(args[i].c_str()))
            {
                bBoardInstanceBatchingEnabled = false;
                LOG_INFO("ApplicationProcessor runtime option board_instance_batching=false");
            }

            bool bMatchedRenderer = false;
            if (TryParseRendererOption(args[i], mainViewRenderer, bMatchedRenderer))
            {
                LOG_INFO("ApplicationProcessor runtime option renderer=%s",
                         mainViewRenderer == Rendering::RenderingMainViewRenderer::PathTracing
                             ? "path-tracing" : "raster");
            }
            else if (bMatchedRenderer)
            {
                LOG_WARNING("ApplicationProcessor runtime option --renderer ignored: value must be 'raster' or 'path-tracing'");
            }

            bool bMatchedSamples = false;
            if (TryParsePathTracingSamplesPerFrameOption(args[i], pathTracingSamplesPerFrame,
                                                         bMatchedSamples))
            {
                LOG_INFO("ApplicationProcessor runtime option path_tracing_samples_per_frame=%u",
                         pathTracingSamplesPerFrame);
            }
            else if (bMatchedSamples)
            {
                LOG_WARNING("ApplicationProcessor runtime option --path-tracing-samples-per-frame ignored: value must be 1-1024");
            }

            bool bMatchedTransport = false;
            if (TryParsePathTracingTransportOption(args[i], pathTracingTransport, bMatchedTransport))
            {
                LOG_INFO("ApplicationProcessor runtime option path_tracing_transport=%u",
                         static_cast<unsigned int>(pathTracingTransport));
            }
            else if (bMatchedTransport)
            {
                LOG_WARNING("ApplicationProcessor runtime option --path-tracing-transport ignored: value must be 'full', 'direct', 'single-diffuse-bounce' or 'two-diffuse-bounces'");
            }

            bool bMatchedSampleBatch = false;
            if (TryParsePathTracingSampleBatchOption(args[i], pathTracingSampleBatch, bMatchedSampleBatch))
            {
                LOG_INFO("ApplicationProcessor runtime option path_tracing_sample_batch=%u",
                         pathTracingSampleBatch);
            }
            else if (bMatchedSampleBatch)
            {
                LOG_WARNING("ApplicationProcessor runtime option --path-tracing-sample-batch ignored: value must be 0-255");
            }

            bool bMatchedPixelSampling = false;
            if (TryParsePathTracingPixelSamplingOption(args[i], pathTracingPixelSampling,
                                                       bMatchedPixelSampling))
            {
                LOG_INFO("ApplicationProcessor runtime option path_tracing_pixel_sampling=%u",
                         static_cast<unsigned int>(pathTracingPixelSampling));
            }
            else if (bMatchedPixelSampling)
            {
                LOG_WARNING("ApplicationProcessor runtime option --path-tracing-pixel-sampling ignored: value must be 'box' or 'center'");
            }

            bool bMatchedDebugOutput = false;
            if (TryParsePathTracingDebugOutputOption(args[i], pathTracingDebugOutput,
                                                     bMatchedDebugOutput))
            {
                LOG_INFO("ApplicationProcessor runtime option path_tracing_debug_output=%u",
                         static_cast<unsigned int>(pathTracingDebugOutput));
            }
            else if (bMatchedDebugOutput)
            {
                LOG_WARNING("ApplicationProcessor runtime option --path-tracing-debug-output ignored: value must be 'none', 'albedo', 'shading-normal', 'metallic-roughness', 'hit-distance' or 'sun-visibility'");
            }

            bool bMatchedDirectBrdf = false;
            if (TryParseRasterDirectBrdfOption(args[i], rasterDirectBrdf, bMatchedDirectBrdf))
            {
                LOG_INFO("ApplicationProcessor runtime option raster_direct_brdf=%u",
                         static_cast<unsigned int>(rasterDirectBrdf));
            }
            else if (bMatchedDirectBrdf)
            {
                LOG_WARNING("ApplicationProcessor runtime option --raster-direct-brdf ignored: value must be 'neural' or 'analytic'");
            }

            bool bMatchedVisibilityBuffer = false;
            if (TryParseVisibilityBufferOption(args[i], visibilityBufferMode, bMatchedVisibilityBuffer))
            {
                LOG_INFO("ApplicationProcessor runtime option visibility_buffer=%u",
                         static_cast<unsigned int>(visibilityBufferMode));
            }
            else if (bMatchedVisibilityBuffer)
            {
                LOG_WARNING("ApplicationProcessor runtime option --visibility-buffer "
                            "ignored: value must be 'off', 'on' or 'debug'");
            }

            bool bMatchedSwRaster = false;
            if (TryParseSwRasterOption(args[i], swRasterMode, bMatchedSwRaster))
            {
                LOG_INFO("ApplicationProcessor runtime option sw_raster=%u",
                         static_cast<unsigned int>(swRasterMode));
            }
            else if (bMatchedSwRaster)
            {
                LOG_WARNING("ApplicationProcessor の起動引数 --sw-raster "
                            "を無視します: 値は 'off' か 'on' にしてください");
            }

            bool bMatchedSwRasterMaxPixels = false;
            if (TryParseSwRasterMaxPixelsOption(args[i], swRasterMaxPixels, bMatchedSwRasterMaxPixels))
            {
                LOG_INFO("ApplicationProcessor runtime option sw_raster_max_px=%.2f", swRasterMaxPixels);
            }
            else if (bMatchedSwRasterMaxPixels)
            {
                LOG_WARNING("ApplicationProcessor の起動引数 --sw-raster-max-px "
                            "を無視します: 値は正の数にしてください");
            }

#if NORVES_BUILD_DEVELOPMENT
            // --depth-convention=reversed|standard: 起動時に深度の規約を選ぶ。不正な値は起動時のエラー
            bool bMatchedDepthConvention = false;
            if (!TryParseDepthConventionOption(args[i], depthConventionMode, bMatchedDepthConvention) &&
                bMatchedDepthConvention)
            {
                bInvalidDepthConvention = true;
                LOG_ERROR("ApplicationProcessor の起動引数 --depth-convention の値が不正です: 'reversed' か 'standard' にしてください");
            }
#endif

            // --shadow-method=csm|vsm: 太陽の影の方式（既定は BootConfig::DefaultSunShadowMethod）。不正な値は起動時のエラー
            bool bMatchedShadowMethod = false;
            if (TryParseShadowMethodOption(args[i], shadowMethod, bMatchedShadowMethod))
            {
                LOG_INFO("ApplicationProcessor runtime option shadow_method=%u",
                         static_cast<unsigned int>(shadowMethod));
            }
            else if (bMatchedShadowMethod)
            {
                bInvalidShadowMethod = true;
                LOG_ERROR("ApplicationProcessor の起動引数 --shadow-method の値が不正です: 'csm' か 'vsm' にしてください");
            }

            // --point-shadow-method=cube|vsm: 点光源の影の方式（既定は BootConfig::DefaultPointShadowMethod）。vsm は --shadow-method=vsm のときだけ効く。不正な値は起動時のエラー
            bool bMatchedPointShadowMethod = false;
            if (TryParsePointShadowMethodOption(args[i], pointShadowMethod, bMatchedPointShadowMethod))
            {
                LOG_INFO("ApplicationProcessor runtime option point_shadow_method=%u",
                         static_cast<unsigned int>(pointShadowMethod));
            }
            else if (bMatchedPointShadowMethod)
            {
                bInvalidPointShadowMethod = true;
                LOG_ERROR("ApplicationProcessor の起動引数 --point-shadow-method の値が不正です: 'cube' か 'vsm' にしてください");
            }

            // --vsm-pool-pages=<n>: VSM の物理ページのプールのページの数（既定 4096）。不正な値は起動時のエラー
            bool bMatchedVsmPoolPages = false;
            if (TryParseVsmPoolPagesOption(args[i], vsmPoolPages, bMatchedVsmPoolPages))
            {
                LOG_INFO("ApplicationProcessor runtime option vsm_pool_pages=%u", vsmPoolPages);
            }
            else if (bMatchedVsmPoolPages)
            {
                bInvalidVsmPoolPages = true;
                LOG_ERROR("ApplicationProcessor の起動引数 --vsm-pool-pages の値が不正です: 1 以上の整数にしてください");
            }

            // --quality-tier=high|medium|low: 描画品質のティア(既定は high)。不正な値は起動時のエラー
            bool bMatchedQualityTier = false;
            if (TryParseQualityTierOption(args[i], qualityTier, bMatchedQualityTier))
            {
                LOG_INFO("ApplicationProcessor の起動引数: quality_tier=%s",
                         Rendering::GetQualityTierName(qualityTier));
            }
            else if (bMatchedQualityTier)
            {
                bInvalidQualityTier = true;
                LOG_ERROR("ApplicationProcessor の起動引数 --quality-tier の値が不正です: 'high'・'medium'・'low' のどれかにしてください");
            }

            bool bMatchedDynamicResolutionTarget = false;
            if (!TryParseDynamicResolutionTargetOption(args[i], dynamicResolutionTargetMs, bMatchedDynamicResolutionTarget) &&
                bMatchedDynamicResolutionTarget)
            {
                bInvalidDynamicResolutionTarget = true;
                LOG_ERROR("起動引数 --dynamic-resolution-target-ms には 0 より大きく 1000 以下の有限の数を指定してください");
            }

            // --shadow-probe: 太陽の影の標本のパスを足す（統計が有効な構成のみ。Release では無視される）。
            // 太陽が無いフレーム（夜）は点光源を測る。--shadow-probe=point は太陽の有無に依らず点光源だけを測る
            if (args[i] == TEXT("--shadow-probe"))
            {
                bShadowProbe = true;
                LOG_INFO("ApplicationProcessor runtime option shadow_probe=1");
            }
            else if (args[i] == TEXT("--shadow-probe=point"))
            {
                bShadowProbe = true;
                bShadowProbePointOnly = true;
                LOG_INFO("ApplicationProcessor runtime option shadow_probe=point");
            }

            bool bMatchedToneMap = false;
            if (TryParseToneMapOption(args[i], toneMapOperator, bMatchedToneMap))
            {
                bToneMapOperatorRequested = true;
                LOG_INFO("ApplicationProcessor runtime option tone_map=%u",
                         static_cast<unsigned int>(toneMapOperator));
            }
            else if (bMatchedToneMap)
            {
                LOG_WARNING("ApplicationProcessor runtime option --tone-map ignored: value must be 'aces' or 'aces20-lut'");
            }

#if NORVES_ENABLE_STATS
            bool bMatchedDebugOverlay = false;
            String debugOverlayError;
            if (TryParseDebugOverlayOption(args[i], debugOverlaySelection, debugOverlayError, bMatchedDebugOverlay))
            {
                bDebugOverlayRequested = true;
                LOG_INFO("ApplicationProcessor DEBUG_OVERLAY_OPTION 起動引数 --debug-overlay を受け付けた name=%s mode=%s min=%g max=%g",
                         debugOverlaySelection.Name.c_str(),
                         Rendering::DebugOverlayModeToString(debugOverlaySelection.Mode),
                         static_cast<double>(debugOverlaySelection.RangeMin),
                         static_cast<double>(debugOverlaySelection.RangeMax));
            }
            else if (bMatchedDebugOverlay)
            {
                LOG_WARNING("ApplicationProcessor DEBUG_OVERLAY_OPTION_INVALID 起動引数 --debug-overlay を無視する: %s"
                            "（<名前>[:rgb|heat|vector][:最小,最大] の形にする）",
                            debugOverlayError.c_str());
            }
#endif

            bool bMatchedFilmGrain = false;
            if (TryParseFilmGrainOption(args[i], filmGrainStrength, filmGrainSeed, bMatchedFilmGrain))
            {
                bFilmGrainRequested = true;
                LOG_INFO("ApplicationProcessor runtime option film_grain strength=%g seed=%u",
                         static_cast<double>(filmGrainStrength), static_cast<unsigned int>(filmGrainSeed));
            }
            else if (bMatchedFilmGrain)
            {
                LOG_WARNING("ApplicationProcessor runtime option --film-grain ignored: strength must be 0-1 and seed a 32-bit integer");
            }

            bool bMatchedSequenceFrame = false;
            if (TryParsePathTracingSequenceOption(args[i], pathTracingSequenceFrame,
                                                  bMatchedSequenceFrame))
            {
                LOG_INFO("ApplicationProcessor runtime option path_tracing_sequence_frame frame_duration=%g shutter=%g aperture=%g focus_distance=%g",
                         static_cast<double>(pathTracingSequenceFrame.FrameDuration),
                         static_cast<double>(pathTracingSequenceFrame.ShutterDuration),
                         static_cast<double>(pathTracingSequenceFrame.Aperture),
                         static_cast<double>(pathTracingSequenceFrame.FocusDistance));
            }
            else if (bMatchedSequenceFrame)
            {
                LOG_WARNING("ApplicationProcessor runtime option ignored: --path-tracing-frame-duration and --path-tracing-aperture must be positive, --path-tracing-shutter and --path-tracing-focus-distance must be non-negative (decimal or a/b)");
            }

            bool bMatchedCapturePng = false;
            if (TryParseCapturePngOption(args[i], m_CapturePngPath, bMatchedCapturePng))
            {
                LOG_INFO("ApplicationProcessor runtime option capture_png=1");
            }
            else if (bMatchedCapturePng)
            {
                LOG_WARNING("ApplicationProcessor runtime option --capture-png ignored: path must not be empty");
            }

            bool bMatchedFixedFrameDelta = false;
            if (TryParseFixedFrameDeltaOption(args[i], fixedFrameNumeratorNanoseconds,
                fixedFrameDenominator, bMatchedFixedFrameDelta))
            {
                bFixedFrameDelta = true;
                LOG_INFO("ApplicationProcessor runtime option fixed_frame_dt_ns=%lld/%lld",
                         static_cast<long long>(fixedFrameNumeratorNanoseconds),
                         static_cast<long long>(fixedFrameDenominator));
            }
            else if (bMatchedFixedFrameDelta)
            {
                LOG_WARNING("ApplicationProcessor runtime option --fixed-frame-dt を無視する: "
                            "0 より大きく 1 秒以下の小数か分数（例 1/24・0.0125）で指定する");
            }

            if (IsCaptureUiOption(args[i]))
            {
                bCaptureUi = true;
            }

            if (IsPipelineCacheOption(args[i]))
            {
                if (args[i] == TEXT("--pipeline-cache=off") || args[i] == TEXT("--pipeline-cache=on"))
                {
                    bPipelineCacheEnabled = args[i] == TEXT("--pipeline-cache=on");
                    LOG_INFO("PIPELINE_CACHE_OPTION value=%s 起動引数を受け付けました",
                             bPipelineCacheEnabled ? "on" : "off");
                }
                else
                {
                    LOG_WARNING("PIPELINE_CACHE_OPTION_INVALID 起動引数 --pipeline-cache には on または off を指定してください");
                }
            }

            if (IsNoWarmupOption(args[i]))
            {
                bSkipWarmup = true;
                LOG_INFO("PIPELINE_WARMUP_OPTION enabled=0 起動引数 --no-warmup を受け付けました");
            }

            if (IsCaptureDeterministicOption(args[i]))
            {
                bCaptureDeterministic = true;
            }

#if NORVES_BUILD_DEVELOPMENT
            // 撮影の HDR は測光の照合のための開発ビルドの機能（Release では読まない）
            if (IsCaptureHdrOption(args[i]))
            {
                m_bCaptureHdr = true;
            }
            // 撮影の AOV も照合のための開発ビルドの機能（パスは統計が有効な構成だけにある）
            if (IsCaptureAovOption(args[i]))
            {
                m_bCaptureAov = true;
                bCaptureAovPass = true;
            }
            // --aov-export= などの書き出しの設定（--capture-aov と併せたときだけ効く。複数視点の撮影は Game の側が同じ引数を読む）
            if (Rendering::TryParseAovExportArgument(args[i], m_CaptureAovExport))
            {
                bAovExportArgumentSeen = true;
            }
            if (args[i].size() >= captureSessionPrefix.size() &&
                args[i].substr(0, captureSessionPrefix.size()) == captureSessionPrefix)
            {
                const String path = args[i].substr(captureSessionPrefix.size());
                if (path.empty())
                {
                    LOG_WARNING("ApplicationProcessor runtime option --capture-session は空のパスを指定されたため無視する");
                }
                else
                {
                    captureSessionPath = path;
                }
            }
#endif

            if (IsWindowBackgroundOption(args[i]))
            {
                bWindowBackground = true;
                LOG_INFO("ApplicationProcessor runtime option window_background=1");
            }

            bool bMatchedWindowSize = false;
            if (TryParseWindowSizeOption(args[i], windowWidth, windowHeight, bMatchedWindowSize))
            {
                bFixedWindowSize = true;
#if NORVES_BUILD_DEVELOPMENT
                bWindowSizeSpecified = true;
#endif
                LOG_INFO("ApplicationProcessor runtime option window_size=%dx%d", windowWidth, windowHeight);
            }
            else if (bMatchedWindowSize)
            {
                LOG_WARNING("ApplicationProcessor runtime option --window-size ignored: <幅>x<高さ>（幅は 64 から 7680、高さは 64 から 4320）で指定する");
            }
        }

#if NORVES_BUILD_DEVELOPMENT
        Diagnostics::ConfigureDebugCrash(config.Arguments);

        if (!captureSessionPath.empty() && !m_CapturePngPath.empty())
        {
            LOG_WARNING("ApplicationProcessor runtime option --capture-session と --capture-png は併用できない");
        }
        else if (!captureSessionPath.empty())
        {
            bCaptureSessionEnabled = true;
            bCaptureAovPass = true;
            bCaptureDeterministic = true;

            Rendering::CaptureSessionPlan plan;
            String error;
            if (!Rendering::LoadCaptureSessionFile(captureSessionPath, plan, error))
            {
                LOG_ERROR("ApplicationProcessor 撮影セッションを読み込めなかった path=%s reason=%s",
                          captureSessionPath.c_str(), error.c_str());
            }
            else
            {
                const int sessionWidth = static_cast<int>(plan.Width);
                const int sessionHeight = static_cast<int>(plan.Height);
                if (bWindowSizeSpecified && (windowWidth != sessionWidth || windowHeight != sessionHeight))
                {
                    LOG_WARNING("CAPTURE_SESSION --window-size=%dx%d を無視し、撮影セッションの解像度 %dx%d を使う",
                                windowWidth, windowHeight, sessionWidth, sessionHeight);
                }
                windowWidth = sessionWidth;
                windowHeight = sessionHeight;
                bFixedWindowSize = true;
            }
            LOG_INFO("ApplicationProcessor runtime option capture_session=1 path=%s window=%dx%d",
                     captureSessionPath.c_str(), windowWidth, windowHeight);
        }
#endif

        // 撮影や --window-size で指定した寸法を、モニターの大きさや作業領域に合わせて変えない。
        if (bFixedWindowSize)
        {
            if (display.Mode != WindowMode::Windowed)
            {
                LOG_INFO("指定した大きさで起動するためウィンドウ表示に切り替える reason=%s",
                         bCaptureLaunch ? "capture" : "window_size");
            }
            display.Mode = WindowMode::Windowed;
            display.ClientWidth = windowWidth;
            display.ClientHeight = windowHeight;
        }
        display.Sanitize();

#if NORVES_BUILD_DEVELOPMENT
        if (IsRayTracingDisabledByEnvironment())
        {
            capabilityOverrides.bDisableRayTracing = true;
            LOG_INFO("ApplicationProcessor の環境変数 NORVES_FORCE_NO_RT=1（RT の拡張を有効にしない）");
        }
#endif

        // 乱数と時計の初期化には、再生ファイルに記録された値を優先する。
        if (replayOptions.HasAny())
        {
            m_InputReplaySession = Container::MakeUnique<Input::InputReplaySession>();
            String error;
            if (!replayOptions.ReplayPath.empty() && !m_InputReplaySession->LoadReplay(replayOptions.ReplayPath, error))
            {
                LOG_ERROR("入力の再生のファイルを読めないため再生しない: %s", error.c_str());
            }

            if (const auto* header = m_InputReplaySession->GetReplayHeader())
            {
                if (bSeedFromArgument && masterSeed != header->MasterSeed)
                {
                    LOG_WARNING("--seed の指定と記録が異なるため、再生ファイルのヘッダのシードを使います");
                }
                masterSeed = header->MasterSeed;
                bSeedFromArgument = true;
                LOG_INFO("INPUT_REPLAY_SEED seed=%llu", static_cast<unsigned long long>(masterSeed));

                if (header->bFixedStep)
                {
                    if (bFixedFrameDelta)
                    {
                        // 交差積の桁あふれを避け、約分後の分子と分母を比べる。
                        const auto argGcd = std::gcd(fixedFrameNumeratorNanoseconds, fixedFrameDenominator);
                        const auto replayGcd = std::gcd(header->FixedStepNumeratorNanoseconds, header->FixedStepDenominator);
                        if (fixedFrameNumeratorNanoseconds / argGcd != header->FixedStepNumeratorNanoseconds / replayGcd ||
                            fixedFrameDenominator / argGcd != header->FixedStepDenominator / replayGcd)
                        {
                            LOG_WARNING("--fixed-frame-dt の指定と記録が異なるため、再生ファイルのヘッダの刻みを使います");
                        }
                    }
                    bFixedFrameDelta = true;
                    bFixedFrameDeltaFromReplay = true;
                    fixedFrameNumeratorNanoseconds = header->FixedStepNumeratorNanoseconds;
                    fixedFrameDenominator = header->FixedStepDenominator;
                }
            }
        }

        const auto seedSource = bSeedFromArgument
                                    ? NorvesLib::Random::ERandomSeedSource::Argument
                                    : NorvesLib::Random::ERandomSeedSource::Clock;
        if (!bSeedFromArgument)
        {
            masterSeed = NorvesLib::Random::RandomStreamRegistry::MakeClockSeed();
        }
        GEngine->GetRandomStreams().Initialize(masterSeed, seedSource);
        LOG_INFO("RANDOM_MASTER_SEED seed=%llu source=%s",
                 static_cast<unsigned long long>(masterSeed), bSeedFromArgument ? "arg" : "clock");

        // 決定的な撮影: 経過時間を 1/60 秒に固定し、描画は1フレームずつGameThreadで行う（RenderThread が
        // フレームを飛ばしたり遅れたりして、撮る瞬間の履歴が変わらないようにする）。
        if (bCaptureDeterministic)
        {
            if (m_CapturePngPath.empty() && !bCaptureSessionEnabled)
            {
                LOG_WARNING("ApplicationProcessor runtime option --capture-deterministic "
                            "は --capture-png が無いので無視する");
                bCaptureDeterministic = false;
            }
            else
            {
                GEngine->GetDeterministicCapture().Enable();
                m_FixedFrameClock.SetStepNanoseconds(DeterministicCapture::FixedDeltaNanoseconds);
                m_FrameClock->ResetFixedTimeline();
                if (bFixedFrameDelta && !bFixedFrameDeltaFromReplay)
                {
                    LOG_WARNING("ApplicationProcessor runtime option --fixed-frame-dt は --capture-deterministic の 1/60 秒を優先するため無視する");
                }
                if (bEnableMultiThreadedRendering)
                {
                    bEnableMultiThreadedRendering = false;
                }
                LOG_INFO("ApplicationProcessor runtime option capture_deterministic=1 "
                         "render_thread=st fixed_delta_s=%.6f",
                         static_cast<double>(DeterministicCapture::FixedDeltaSeconds));
            }
        }

        if (!bCaptureDeterministic && bFixedFrameDelta)
        {
            if (!m_FixedFrameClock.SetStep(fixedFrameNumeratorNanoseconds, fixedFrameDenominator))
            {
                LOG_ERROR("フレームの刻みを固定できません。fixed_frame_dt_ns=%lld/%lld",
                          static_cast<long long>(fixedFrameNumeratorNanoseconds),
                          static_cast<long long>(fixedFrameDenominator));
            }
            m_FrameClock->ResetFixedTimeline();
        }

        // 撮影の設定も反映した実際の刻みを記録する。
        if (m_InputReplaySession)
        {
            m_InputReplaySession->Configure(replayOptions, args, masterSeed, m_FixedFrameClock.IsEnabled(),
                                            m_FixedFrameClock.GetStepNumeratorNanoseconds(), m_FixedFrameClock.GetStepDenominator());
        }

        // 撮影はアセットの読み込みが落ち着いた後の画面を取る。描画フレーム数の指定が無ければ既定値を使う。
        // 通常の撮影では Canvas を無効にし、--capture-ui のときだけ残す。ImGui の overlay はどちらでも描かない。
        if (!m_CapturePngPath.empty())
        {
            exitFrameOptions.bWaitForAssetSettle = true;
            if (exitFrameOptions.RenderedTarget == 0)
            {
                exitFrameOptions.RenderedTarget = kCapturePngDefaultSettledRenderedFrames;
            }
            if (bEnableCanvasView && !bCaptureUi)
            {
                LOG_WARNING("ApplicationProcessor runtime option --enable-canvas-view ignored with --capture-png");
                bEnableCanvasView = false;
            }
            else if (bEnableCanvasView && bCaptureUi)
            {
                LOG_INFO("ApplicationProcessor runtime option capture_ui=1 (Canvas を撮影に載せる)");
            }
            LOG_INFO("ApplicationProcessor capture_png settled_rendered_frames=%llu",
                     static_cast<unsigned long long>(exitFrameOptions.RenderedTarget));
            if (m_bCaptureHdr)
            {
                LOG_INFO("ApplicationProcessor runtime option capture_hdr=1");
            }
            if (m_bCaptureAov)
            {
                LOG_INFO("ApplicationProcessor runtime option capture_aov=1");
                if (m_CaptureAovExport.IsAnyRequested() || !m_CaptureAovExport.bValid)
                {
                    LOG_INFO("ApplicationProcessor runtime option aov_export depth_z=%d depth_dist=%d normal_view=%d mask=%d depth_png_mapping=%s depth_near=%.9g depth_far=%.9g valid=%d",
                             m_CaptureAovExport.bDepthZ ? 1 : 0, m_CaptureAovExport.bDepthDistance ? 1 : 0,
                             m_CaptureAovExport.bNormalView ? 1 : 0, m_CaptureAovExport.bMask ? 1 : 0,
                             Rendering::GetAovDepthPngMappingName(m_CaptureAovExport.DepthPngMapping),
                             static_cast<double>(m_CaptureAovExport.DepthNearMeters),
                             static_cast<double>(m_CaptureAovExport.DepthFarMeters),
                             m_CaptureAovExport.bValid ? 1 : 0);
                }
            }
        }
        else
        {
            if (bCaptureUi)
            {
                LOG_WARNING("ApplicationProcessor runtime option --capture-ui は --capture-png が無いので撮影には効かない（Canvas の有無は起動設定に従う）");
            }
            if (m_bCaptureHdr)
            {
                LOG_WARNING("ApplicationProcessor runtime option --capture-hdr は --capture-png が無いので無視する");
                m_bCaptureHdr = false;
            }
            m_bCaptureAov = false;
        }
        // --aov-export などは --capture-aov と併せたときだけ効く（1 枚の撮影はここで、複数視点の撮影は Game の側で使う）
        if (!bCaptureAovPass && bAovExportArgumentSeen)
        {
            LOG_WARNING("ApplicationProcessor runtime option --aov-export・--depth-png-mapping・--depth-near・--depth-far は --capture-aov と併せたときだけ効くので無視する");
        }
        if (!m_bCaptureAov)
        {
            m_CaptureAovExport = {};
        }

        const Detail::ExitFrameSelection exitFrameSelection = Detail::SelectExitFrameSelection(exitFrameOptions);
        m_ExitAfterFrames = exitFrameSelection.Metric == Detail::ExitFrameMetric::GameThreadFrames ? exitFrameSelection.Target : 0;
        m_ExitAfterRenderedFrames = exitFrameSelection.Metric == Detail::ExitFrameMetric::RenderedFrames ? exitFrameSelection.Target : 0;
        m_bWaitForAssetSettle = exitFrameSelection.bWaitForAssetSettle;
        if (exitFrameOptions.LegacyTarget > 0 && exitFrameOptions.RenderedTarget > 0)
        {
            LOG_WARNING("ApplicationProcessor runtime option --exit-after-rendered-frames takes precedence over --exit-after-frames");
        }
        if (exitFrameOptions.bWaitForAssetSettle && m_ExitAfterRenderedFrames == 0)
        {
            LOG_WARNING("ApplicationProcessor runtime option --wait-for-asset-settle ignored without --exit-after-rendered-frames");
        }

        if (bInvalidShadowMethod || bInvalidPointShadowMethod || bInvalidVsmPoolPages || bInvalidQualityTier ||
            bInvalidDynamicResolutionTarget)
        {
            return FailStartup("invalid_shadow_settings");
        }

#if NORVES_BUILD_DEVELOPMENT
        if (bInvalidDepthConvention)
        {
            return FailStartup("invalid_depth_convention");
        }
        // ハンドラの事前初期化と描画の初期化より前に、深度の規約を一度だけ確定する。
        NorvesLib::Core::GEngine.SetDepthConventionMode(depthConventionMode);
        LOG_INFO("DEPTH_CONVENTION mode=%s",
                 depthConventionMode == Rendering::DepthConventionMode::Reversed ? "reversed" : "standard");
#endif

        // OnPreInitialize呼び出し
        auto *handler = GEngine->GetApplicationHandler();
        if (handler && !handler->OnPreInitialize(args))
        {
            LOG_ERROR("OnPreInitialize failed");
            return FailStartup("pre_initialize_failed");
        }

        // プラットフォームアプリケーションを作成
        if (!CreatePlatformApplication(config))
        {
            LOG_ERROR("Failed to create platform application");
            return FailStartup("platform_application_create_failed");
        }
        GApplicationLifecycleState.bPlatform = true;

        bool bWindowCreated;
        {
            Debug::ScopedStartupStage stage(Debug::StartupStageNames::WindowCreated);
            bWindowCreated = CreateConfiguredMainWindow(config, display, bWindowBackground, !bFixedWindowSize);
            stage.SetSuccess(bWindowCreated);
        }
        if (!bWindowCreated)
        {
            LOG_ERROR("主窓を作成できなかった");
            return FailStartup("main_window_create_failed");
        }
        GApplicationLifecycleState.bWindow = true;
        GEngine->SetStartupDisplaySettings(display);

        // RHI初期化（エンジン層の責務）
        {
            RHI::RHIDeviceDesc deviceDesc;
            deviceDesc.Api = config.Api;
            deviceDesc.bEnableValidation = config.bEnableRHIValidation;
            deviceDesc.PreferredDevice = preferredGpu;
#if NORVES_BUILD_DEVELOPMENT
            deviceDesc.Overrides = capabilityOverrides;
#endif

            const auto& userDataDir = NorvesLib::Core::GEngine.GetRuntimePaths().GetUserDataDirectory();
            if (bPipelineCacheEnabled && !userDataDir.empty())
            {
                deviceDesc.PipelineCachePath =
                    Platform::JoinPath(Platform::JoinPath(userDataDir, "PipelineCache"), "pipeline_cache.bin");
                LOG_INFO("PIPELINE_CACHE path=\"%s\" キャッシュの保存先を設定しました", deviceDesc.PipelineCachePath.c_str());
            }
            else
            {
                LOG_INFO("PIPELINE_CACHE disabled reason=%s ディスクのキャッシュを無効にしました",
                         bPipelineCacheEnabled ? "no_user_data_dir" : "argument");
            }

            RHI::RHIDeviceCreateFailure deviceFailure;
#if NORVES_ENABLE_STARTUP_PROFILE
            GEngine->GetStartupProfile().SetPipelineCacheEnabled(!deviceDesc.PipelineCachePath.empty());
#endif
            {
                Debug::ScopedStartupStage stage(Debug::StartupStageNames::RhiDeviceCreate);
                m_Device = RHI::CreateRHIDevice(deviceDesc, &deviceFailure);
                stage.SetSuccess(m_Device != nullptr);
            }
            if (!m_Device)
            {
                if (deviceFailure.bNoSuitableDevice)
                {
                    // 適合する GPU が無い。ランチャーが窓を出して終了コード 3 で終えるよう、致命的なエラーの写しに入れる。
                    // 巻き戻しは写しが既にあるときは GEngine から取り直さないので、ここで入れた値が残る。
                    m_FatalErrorSnapshot = {};
                    m_FatalErrorSnapshot.Kind = FatalErrorKind::NoSuitableGpu;
                    m_FatalErrorSnapshot.Message = deviceFailure.Reason;
                    m_FatalErrorSnapshot.DetectedGpuNames = deviceFailure.DetectedDeviceNames;
                    m_bHasFatalErrorSnapshot = true;

                    String joinedNames;
                    for (size_t nameIndex = 0; nameIndex < deviceFailure.DetectedDeviceNames.size(); ++nameIndex)
                    {
                        if (nameIndex > 0)
                        {
                            joinedNames += "; ";
                        }
                        joinedNames += deviceFailure.DetectedDeviceNames[nameIndex];
                    }
                    NORVES_LOG_ERROR("Engine", "FATAL_ERROR kind=%s gpus=%zu names=\"%s\"",
                                     ToString(FatalErrorKind::NoSuitableGpu),
                                     deviceFailure.DetectedDeviceNames.size(),
                                     joinedNames.c_str());
                }
                LOG_ERROR("Failed to initialize RHI");
                return FailStartup(deviceFailure.Reason.empty() ? "rhi_device_create_failed" : deviceFailure.Reason.c_str());
            }
            GApplicationLifecycleState.bDevice = true;
        }
        LOG_INFO("RHI initialized successfully");
#if NORVES_BUILD_DEVELOPMENT
        if (Diagnostics::ShouldFailStartupForDebugCrash())
        {
            return FailStartup("debug_crash_startup_fail");
        }
#endif

        // レンダリングシステムを初期化
        {
            Rendering::RenderWorldSettings renderSettings;
            renderSettings.Device = m_Device;
            const auto* mainWindow = GEngine->GetMainWindow();
            renderSettings.WindowHandle = mainWindow->GetNativeHandle();
            // ボーダレス表示や作業領域に合わせた縮小で、実寸が指定値と異なることがある。
            int clientWidth = 0;
            int clientHeight = 0;
            if (!mainWindow->GetClientSize(clientWidth, clientHeight))
            {
                clientWidth = display.ClientWidth;
                clientHeight = display.ClientHeight;
            }
            renderSettings.Width = static_cast<uint32_t>(clientWidth);
            renderSettings.Height = static_cast<uint32_t>(clientHeight);
            renderSettings.BackBufferCount = 2;
            // 起動設定の表示設定（保存した設定を重ねて補正した値）を使う。
            renderSettings.bVSync = GEngine->GetDisplaySettings().bVSync;
            renderSettings.RenderScale = GEngine->GetDisplaySettings().RenderScale;
            renderSettings.HdrPresentation = GEngine->PrepareStartupHdrPresentation();
            renderSettings.bEnableMultiThreadedRendering = bEnableMultiThreadedRendering;
            renderSettings.bEnableValidation = config.bEnableRHIValidation;
            renderSettings.MainViewRenderer = mainViewRenderer;
            renderSettings.PathTracingSamplesPerFrame = pathTracingSamplesPerFrame;
            renderSettings.PathTracingTransport = pathTracingTransport;
            renderSettings.PathTracingPixelSamplingMode = pathTracingPixelSampling;
            renderSettings.PathTracingSampleBatch = pathTracingSampleBatch;
            renderSettings.PathTracingDebug = pathTracingDebugOutput;
            renderSettings.RasterDirectBrdfMode = rasterDirectBrdf;
            renderSettings.VisibilityBuffer = visibilityBufferMode;
            renderSettings.SwRaster = swRasterMode;
            renderSettings.SwRasterMaxPixels = swRasterMaxPixels;
            renderSettings.bShadowProbe = bShadowProbe;
            renderSettings.bShadowProbePointOnly = bShadowProbePointOnly;
            renderSettings.bCaptureAov = bCaptureAovPass;
            renderSettings.SunShadowMethod = shadowMethod;
            renderSettings.PointLightShadowMethod = pointShadowMethod;
            renderSettings.VsmPoolPages = vsmPoolPages;

            // 描画品質の表を読み、起動時のティアの設定を初期化に渡す。表を読めないときは既定の表で続ける（警告は QualityManager が出す）。
            {
                Asset::AssetFileReader qualityReader;
                auto& qualityManager = NorvesLib::Core::GEngine.GetQualityManager();
                qualityManager.LoadTable(qualityReader);
                qualityManager.SetInitialTier(qualityTier);
                qualityManager.SetDynamicResolutionAllowed(false);
#if NORVES_ENABLE_STATS
                qualityManager.SetDynamicResolutionTargetOverride(dynamicResolutionTargetMs);
#else
                if (dynamicResolutionTargetMs > 0.0f || qualityManager.GetDynamicResolutionTargetGpuMs() > 0.0f)
                {
                    LOG_WARNING("この構成では GPU 時間を計測できないため、動的解像度の目標を無視します");
                }
#endif
                renderSettings.InitialQualitySettings = qualityManager.GetCurrentSettings();
            }

            if (!GEngine->GetRenderWorld().Initialize(renderSettings))
            {
                LOG_ERROR("Failed to initialize RenderWorld");
                return FailStartup("render_world_initialize_failed");
            }
            GApplicationLifecycleState.bRenderWorld = true;
            // 実行中のティアの切り替えを、RenderWorld がフレームの境目で取り出せるようにつなぐ
            GEngine->GetRenderWorld().SetQualityManager(&NorvesLib::Core::GEngine.GetQualityManager());
#if NORVES_ENABLE_STATS
            Rendering::FrameDiagnosticsSettings diagnostics;
            const String perfTracePrefix = TEXT("--perf-trace=");
            const String hitchDumpPrefix = TEXT("--hitch-dump-dir=");
            const String perfReportPrefix = TEXT("--perf-report=");
            const String scenePrefix = TEXT("--scene=");
            for (const String& argument : config.Arguments)
            {
                if (argument == TEXT("--no-gpu-timing"))
                {
                    diagnostics.bDisableGPUTimingSubscriptions = true;
                }
                else if (argument == TEXT("--perf-trace") ||
                         (argument.size() >= perfTracePrefix.size() &&
                          argument.substr(0, perfTracePrefix.size()) == perfTracePrefix))
                {
                    diagnostics.bPerfTraceRequested = true;
                }
                else if (argument.size() > hitchDumpPrefix.size() &&
                         argument.substr(0, hitchDumpPrefix.size()) == hitchDumpPrefix)
                {
                    diagnostics.HitchDumpDirectory = argument.substr(hitchDumpPrefix.size());
                }
                else if (argument.size() >= perfReportPrefix.size() &&
                         argument.substr(0, perfReportPrefix.size()) == perfReportPrefix)
                {
                    if (argument.size() == perfReportPrefix.size())
                    {
                        LOG_WARNING("--perf-report= の出力先が空なので、この指定を無視します。");
                        continue;
                    }
                    diagnostics.PerfReportPath = argument.substr(perfReportPrefix.size());
                }
                else if (argument.size() >= scenePrefix.size() &&
                         argument.substr(0, scenePrefix.size()) == scenePrefix)
                {
                    diagnostics.Scene = argument.substr(scenePrefix.size());
                }
            }
            GEngine->GetRenderWorld().ConfigureFrameDiagnostics(diagnostics);
#endif
            GEngine->RefreshDisplayHdr();
            if (bCaptureDeterministic)
            {
                GEngine->GetRenderWorld().SetDeterministicCapture(true);
            }
            LOG_INFO("RenderWorld initialized successfully");

            auto &coordinator = GEngine->GetRenderWorld().GetRenderingCoordinator();
            coordinator.SetBoardInstanceBatchingEnabled(bBoardInstanceBatchingEnabled);
#if NORVES_BUILD_DEVELOPMENT
            if (bCaptureSessionEnabled)
            {
                if (auto mainSceneView = coordinator.GetMainSceneView();
                    mainSceneView && mainSceneView->IsTemporalAAForced())
                {
                    // 最初の描画パケットを渡す前に解除する。撮影の成功時も失敗時もプロセスが終了するため、復元は不要。
                    mainSceneView->SetTemporalAAForced(false);
                    LOG_WARNING("CAPTURE_SESSION NORVES_TEMPORAL_AA=1 を撮影セッションの間は無視し、FXAA で撮る");
                }
            }
#endif
#if NORVES_ENABLE_STATS
            if (bDebugOverlayRequested)
            {
                coordinator.SetDebugOverlaySelection(debugOverlaySelection);
            }
#endif

            if (bToneMapOperatorRequested &&
                !ApplyMainViewToneMapOperator(coordinator.GetMainSceneView().get(), toneMapOperator))
            {
                LOG_WARNING("ApplicationProcessor runtime option --tone-map ignored: main view has no ToneMappingPass");
            }

            if (bFilmGrainRequested &&
                !ApplyMainViewFilmGrain(coordinator.GetMainSceneView().get(), filmGrainStrength, filmGrainSeed))
            {
                LOG_WARNING("ApplicationProcessor runtime option --film-grain ignored: main view has no ToneMappingPass");
            }

            if (pathTracingSequenceFrame.bEnabled &&
                !ApplyMainViewPathTracingSequenceFrame(coordinator.GetMainSceneView().get(),
                                                       pathTracingSequenceFrame))
            {
                LOG_WARNING("ApplicationProcessor runtime option --path-tracing-* sequence frame ignored: main view has no PathTracingPass (use --renderer=path-tracing)");
            }

            if (bEnableCanvasView)
            {
                auto canvasView = coordinator.CreateCanvasView();
                if (canvasView)
                {
                    LOG_INFO("CanvasView created from runtime option");
                }
                else
                {
                    LOG_WARNING("CanvasView runtime option was requested but creation failed");
                }
            }

#if NORVES_ENABLE_CORE_TEXT
            if (auto canvasView = coordinator.GetCanvasView())
            {
                auto atlas = MakeShared<FontAtlas>();
                Asset::AssetFileReader reader;
                if (!atlas->Build(FontAtlasDesc{}, reader, GEngine->GetRenderResources().Textures()))
                {
                    NORVES_LOG_ERROR("ApplicationProcessor", "Failed to build default Core text atlas");
                    return FailStartup("default_font_atlas_build_failed");
                }
                GEngine->SetDefaultFontAtlas(atlas);
            }
#endif

            if (coordinator.GetCanvasView())
            {
                Asset::AssetFileReader reader;
                UI::UiSystemInitDesc desc;
                desc.Reader = &reader;
                desc.Textures = &GEngine->GetRenderResources().Textures();
                desc.Strings = &GEngine->GetStringTable();
                GEngine->GetRenderWorld().GetResolution(desc.ViewportWidth, desc.ViewportHeight);
                if (!GEngine->GetUiSystem().Initialize(desc))
                {
                    LOG_WARNING("UI の画像 atlas を利用できないため、利用可能な UI 機能で起動を続けます");
                }
            }
        }

        // ゲームワールドを初期化
        {
            GApplicationLifecycleState.bWorld = true;
            GEngine->GetWorld().Initialize();
            GEngine->GetWorld().SetRenderInterpolationAllowed(!bCaptureDeterministic &&
                                                              !pathTracingSequenceFrame.bEnabled);

            // WorldにメインSceneViewを設定
            auto &coordinator = GEngine->GetRenderWorld().GetRenderingCoordinator();
            auto mainSceneView = coordinator.GetMainSceneView();
            if (mainSceneView)
            {
                GEngine->GetWorld().SetSceneView(mainSceneView.get());
                LOG_INFO("World connected to MainSceneView");
            }
            else
            {
                LOG_WARNING("MainSceneView not available for World");
            }

            LOG_INFO("World initialized successfully");
        }

        const ScriptRuntimeServices scriptServices{
            .Environment = &GEngine->GetEnvironment(),
            .RandomStreams = &GEngine->GetRandomStreams(),
            .InputSystem = &GEngine->GetInputSystem(),
            .InputMapper = &GEngine->GetInputMapper(),
            .SceneQuery = &GEngine->GetSceneQuery(),
            .TimeSystem = &GEngine->GetTimeSystem(),
        };
        ScriptRuntime& scriptRuntime = NorvesLib::Core::GEngine.GetScriptRuntime();
        GApplicationLifecycleState.bScriptRuntime = true;
        if (scriptRuntime.Initialize(GEngine->GetWorld(), scriptServices) != EScriptRuntimeResult::Success)
        {
            LOG_ERROR("ScriptRuntime を初期化できませんでした");
            return FailStartup("script_runtime_initialize_failed");
        }

        // OnInitialize呼び出し
        if (handler && !handler->OnInitialize())
        {
            LOG_ERROR("OnInitialize failed");
            return FailStartup("handler_initialize_failed");
        }
        if (handler)
        {
            GApplicationLifecycleState.bHandlerInitialized = true;
            GApplicationLifecycleState.bPreShutdownPending = true;
            GApplicationLifecycleState.bShutdownPending = true;
        }

        // GameModeステートマシンを作成
        if (handler)
        {
            auto stateMachine = handler->CreateGameModeStateMachine();
            if (stateMachine)
            {
                GEngine->SetGameModeStateMachine(std::move(stateMachine));
                GApplicationLifecycleState.bGameMode = true;
                LOG_INFO("GameMode state machine created successfully");
            }
        }

        // モジュールの寿命を駆動: RenderWorld 初期化成功後(RenderThread 起動済みで RHI 掴み可)・
        // OnPostInitialize 前に InstallAll。Game が誰も Register しなければ registry は空で no-op。
        {
            // 終了時の静止バリアフックを先に登録する(device 解放直前・RenderThread 停止後に
            // ShutdownAll が走る。MT use-after-free を回避)。
            GEngine->GetRenderWorld().SetPreDeviceTeardownHook(&ShutdownModulesPreDeviceTeardown, nullptr);

            if (!Module::GetModuleRegistry().InstallAll(*GEngine))
            {
                LOG_ERROR("Module InstallAll failed");
                return FailStartup("module_install_all_failed");
            }
            GApplicationLifecycleState.bModules = true;
            if (scriptRuntime.IsInitialized())
            {
                const auto& modules = Module::GetModuleRegistry().m_Modules;
                const size_t moduleCount = modules.size();
                for (size_t index = 0; index < moduleCount; ++index)
                {
                    Module::IModule& module = *modules[index];
                    if (scriptRuntime.RegisterModuleBindings(module) != EScriptRuntimeResult::Success)
                    {
                        try
                        {
                            const char* name = module.GetName();
                            LOG_ERROR("モジュール「%s」のスクリプト束縛を登録できませんでした", name != nullptr ? name : "");
                        }
                        catch (...)
                        {
                            LOG_ERROR("スクリプト束縛を登録できなかったモジュールの名前を取得できませんでした");
                        }
                    }
                }
            }

            if (auto* registry = GEngine->GetRenderWorld().GetRenderExtensionRegistry())
            {
                if (!Rendering::RegisterGpuParticleSimulationExtension(*registry))
                {
                    LOG_WARNING("GPU の粒の更新拡張を登録できませんでした");
                }
                for (Module::IRenderModule* renderModule : Module::GetModuleRegistry().GetRenderModules())
                {
                    if (renderModule)
                    {
                        renderModule->RegisterRenderExtensions(*registry);
                    }
                }
            }
        }

        // OnPostInitialize呼び出し
        if (handler)
        {
            handler->OnPostInitialize();
        }

        // Handlerが差替padを登録していなければ標準backendを所有する。
        if (!GEngine->HasGamepadInputDevice() &&
            !GEngine->AddInputDevice(Platform::CreateGamepadDevice()))
        {
            LOG_ERROR("ゲームパッド入力deviceの生成に失敗しました");
            return FailStartup("gamepad_device_create_failed");
        }
        // Handler/モジュールの初期化後に購読し、通知はmessage処理外へ遅延する。
        ConnectInputWindow(GEngine->GetMainWindowShared());
        // ゲームスレッドが走り出す前に初期化時の即時反映を終了する。
        if (auto* registry = GEngine->GetRenderWorld().GetRenderExtensionRegistry())
        {
            registry->CloseInitializationWindow();
        }

        // アプリ側と各機能の登録が済んだので、表の追加設定の未登録のキーをここで 1 回だけ警告する。
        NorvesLib::Core::GEngine.GetQualityManager().ReportUnregisteredExtraKnobs();

        if (!bSkipWarmup)
        {
            bool bWarmupSucceeded = false;
            try
            {
                bWarmupSucceeded = GEngine->GetRenderWorld().GetRenderingCoordinator().RunWarmupFrames(kStartupWarmupFrameCount);
            }
            catch (const std::exception& exception)
            {
                GEngine->ReportFatalError(&exception, exception.what());
                return FailStartup("render_warmup_failed");
            }
            catch (...)
            {
                GEngine->ReportFatalError(nullptr, "不明な例外");
                return FailStartup("render_warmup_failed");
            }
            if (!bWarmupSucceeded)
            {
                LOG_WARNING("PIPELINE_WARMUP result=failed パイプラインのウォームアップを完了できなかったため、起動を続けます");
            }
        }
#if NORVES_BUILD_DEVELOPMENT
        GPipelineCacheRuntimeState.CountsBeforeFirstVisibleFrame = m_Device->GetPipelineCreationCounts();
        GPipelineCacheRuntimeState.bCountsBeforeFirstVisibleFrameCaptured = true;
#endif
        GPipelineCacheRuntimeState.LastSaveTime = std::chrono::steady_clock::now();

        GEngine->SetRunning(true);
        GApplicationLifecycleState.bRunning = true;
        transaction.Commit();
        LOG_INFO("ApplicationProcessor::Initialize() - Initialization completed");

        return true;
    }
    catch (const std::exception& exception)
    {
        LOG_ERROR("ApplicationProcessor::Initialize() - 初期化中に例外が発生しました: %s", exception.what());
        return FailStartup(exception.what());
    }
    catch (...)
    {
        LOG_ERROR("ApplicationProcessor::Initialize() - 初期化中に不明な例外が発生しました");
        return FailStartup("initialize_exception");
    }

    uint32_t ApplicationProcessor::GetFixedUpdateRateHz() const
    {
        return m_FixedStepScheduler->GetRate();
    }

    void ApplicationProcessor::ResetFixedStepRemainder()
    {
        m_FixedStepScheduler->ResetRemainder();
        m_FixedFrameClock.ResetCarry();
    }

    void ApplicationProcessor::ResetFrameClock()
    {
        m_LastFrameTimeNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        m_FramePacer->Reset();
    }

    bool ApplicationProcessor::BeginFrameDeltaReplay(const Container::VariableArray<int64_t>& rawDeltaNanoseconds)
    {
        return m_FrameClock->BeginReplay(rawDeltaNanoseconds);
    }

    void ApplicationProcessor::EndFrameDeltaReplay()
    {
        m_FrameClock->EndReplay();
    }

    bool ApplicationProcessor::IsFrameDeltaReplayActive() const
    {
        return m_FrameClock->IsReplaying();
    }

    int64_t ApplicationProcessor::GetLastRawFrameDeltaNanoseconds() const
    {
        return m_FrameClock->GetLastDeltaNanoseconds();
    }

    void ApplicationProcessor::SetSimulationStepPaused(bool bPaused)
    {
#if NORVES_BUILD_DEVELOPMENT
        m_bSimulationStepPaused = bPaused;
        if (!bPaused)
        {
            m_PendingSimulationSteps = 0;
        }
#else
        (void)bPaused;
#endif
    }

    bool ApplicationProcessor::IsSimulationStepPaused() const
    {
#if NORVES_BUILD_DEVELOPMENT
        return m_bSimulationStepPaused;
#else
        return false;
#endif
    }

    bool ApplicationProcessor::RequestSimulationSteps(uint32_t steps)
    {
#if NORVES_BUILD_DEVELOPMENT
        // 受けた要求は全部の歩数を残す。足すと上限を超える要求は、残りを変えずに断る
        if (!m_bSimulationStepPaused || steps == 0 || m_PendingSimulationSteps > kMaxPendingSimulationSteps ||
            steps > kMaxPendingSimulationSteps - m_PendingSimulationSteps)
        {
            return false;
        }
        m_PendingSimulationSteps += steps;
        return true;
#else
        (void)steps;
        return false;
#endif
    }

    uint32_t ApplicationProcessor::GetPendingSimulationSteps() const
    {
#if NORVES_BUILD_DEVELOPMENT
        return m_PendingSimulationSteps;
#else
        return 0;
#endif
    }

    bool ApplicationProcessor::ShouldAdvanceWorld(bool bBridgeAdvance) const
    {
        const bool bWorldAdvance = bBridgeAdvance && !GEngine->GetSimulationPauseState().IsWorldPaused();
#if NORVES_BUILD_DEVELOPMENT
        return bWorldAdvance && (!m_bSimulationStepPaused || m_PendingSimulationSteps > 0);
#else
        return bWorldAdvance;
#endif
    }

    void ApplicationProcessor::FinishInputReplaySession() noexcept
    {
        if (!m_InputReplaySession || !GEngine)
        {
            return;
        }
        try
        {
            m_InputReplaySession->Finish(GEngine->GetInputSystem(), *this);
        }
        catch (...)
        {
            // 記録の書き出しが途中で止まった場合も、残ったファイルを閉じる。
            m_InputReplaySession.reset();
            try
            {
                LOG_ERROR("入力の再生または記録の終了処理で例外が発生しました");
            }
            catch (...)
            {
                // ログを出せなくても入力機器の停止を続ける。
            }
        }
    }

    int ApplicationProcessor::Run()
    {
        struct RunCleanup
        {
            ApplicationProcessor& Processor;
            FixedStepScheduler& Scheduler;
            ~RunCleanup()
            {
                // 機器の停止時に押下を解除できるよう、例外で抜けた場合も先に遮断を解く。
                Processor.FinishInputReplaySession();
                if (GEngine)
                {
                    (void)GEngine->ShutdownInputDevices();
                    GEngine->GetInputRebindCapture().Detach();
                    GEngine->GetInputDebugOverlay().Detach();
                    GEngine->GetInputMapper().CancelAll();
                    if(auto window=GEngine->GetMainWindowShared()) (void)window->SetCursorMode(ECursorMode::Normal);
                }
                Scheduler.EndRun();
            }
        } cleanup{*this, *m_FixedStepScheduler};
        LOG_INFO("ApplicationProcessor::Run() - Starting main loop");

        m_LastFrameTimeNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        m_FixedFrameClock.Reset();
        m_FrameClock->ResetFixedTimeline();
        if (GEngine)
        {
            GEngine->GetInputMapper().CancelAll();
            if (!GEngine->GetInputDebugOverlay().Attach() || !GEngine->GetInputRebindCapture().Attach())
            {
                LOG_ERROR("入力controllerの配線が一致しないためRunを開始できません");
                Diagnostics::SetStartupFailureReason("input_controller_attach_failed");
                return -1;
            }
        }
        (void)ApplyPendingInputDeviceFocus();
        if (GEngine && !GEngine->InitializeInputDevices())
        {
            LOG_ERROR("入力deviceの開始に失敗しました");
            Diagnostics::SetStartupFailureReason("input_device_start_failed");
            return -1;
        }
        bool inputDeviceWarning = false;
        m_HapticsFailureWarned = false;
        m_FixedStepScheduler->BeginRun();

        while (GEngine && GEngine->IsRunning() && !GEngine->IsExitRequested())
        {
            // 入力システムのフレーム開始（前フレーム状態保存、累積値リセット）
            // ※ProcessPlatformMessagesの前に呼ぶこと。
            //   メッセージ処理中にInjectされた入力をOnUpdateで参照するため。
            int64_t inputFrameTime = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            // 再生中はフレームの先頭で入力時刻を進めない。
            if (m_InputReplaySession)
            {
                inputFrameTime = m_InputReplaySession->MapInputTimeNanoseconds(inputFrameTime, 0);
            }
            if (!BeginInputFrame(inputFrameTime))
            {
                GEngine->GetInputMapper().CancelAll();
                LOG_WARNING("入力frameの開始時刻が不正なため操作を取り消しました");
            }

            // アセットの準備が整ったフレームから、メッセージ処理の前に入力を記録・再生する。
            if (m_InputReplaySession)
            {
                m_InputReplaySession->OnInputFrameBegun(GEngine->GetInputSystem(), *this,
                                                        !m_bWaitForAssetSettle || m_bAssetSettleBaselineLatched);
            }

            (void)SynchronizeInputCursorMode();
            // プラットフォームメッセージ処理
            if (!ProcessPlatformMessages())
            {
                break;
            }

            // 最新のfocus messageを反映した後、Mapper評価前に同frameのpadを供給する。
            const double inputDeviceTime = std::chrono::duration<double>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            const bool inputDevicesHealthy = GEngine->PollInputDevices(inputDeviceTime);
            (void)ApplyPendingInputDeviceFocus();
            if (!inputDevicesHealthy && !inputDeviceWarning)
            {
                LOG_WARNING("入力deviceが未回復のerrorを報告しています");
            }
            inputDeviceWarning = !inputDevicesHealthy;
            // 1フレームの処理
            Tick();
            (void)SynchronizeInputCursorMode();
        }

        FinishInputReplaySession();

        LOG_INFO("ApplicationProcessor::Run() - Main loop ended");

        return GEngine ? GEngine->GetExitCode() : 0;
    }

    bool ApplicationProcessor::TryGetFatalErrorInfo(FatalErrorInfo& outInfo) const
    {
        if (!m_bHasFatalErrorSnapshot)
        {
            return false;
        }

        outInfo = m_FatalErrorSnapshot;
        return true;
    }

    bool ApplicationProcessor::ReportUnrecordedDeviceLost(const char* message) noexcept
    {
        try
        {
            RHI::DeviceLostKind kind{};
            if (GEngine && m_Device && m_Device->TryGetFatalResultKind(kind))
            {
                FatalErrorInfo fatalError;
                if (!GEngine->TryGetFatalErrorInfo(fatalError))
                {
                    const RHI::DeviceLostError error(kind, message);
                    return GEngine->ReportFatalError(&error, error.what());
                }
            }
        }
        catch (...)
        {
        }
        return false;
    }

    void ApplicationProcessor::Shutdown()
    {
        LOG_INFO("ApplicationProcessor::Shutdown() - Starting shutdown");

        ApplicationLifecycleState& lifecycle = GApplicationLifecycleState;
        if (lifecycle.Processor != this)
        {
            return;
        }
        if (lifecycle.bSkeletalSession)
        {
            auto& skeletal = NorvesLib::Core::GEngine.GetSkeletalAssetSession();
            const auto closed = skeletal.Close();
            const auto drained = skeletal.Drain();
            if (drained == SkeletalRuntimeStatus::Deferred)
            {
                // callback内では依存をまだ解体しない。Run外側のShutdownで完了する。
                if (GEngine)
                {
                    GEngine->RequestExit();
                }
                return;
            }
            if (closed != SkeletalRuntimeStatus::Success || drained != SkeletalRuntimeStatus::Drained)
            {
                NORVES_LOG_ERROR("SkeletalAssets", "owner骨格sessionの終了境界に到達できませんでした");
                std::abort();
            }
        }
        DisconnectInputWindow();

        if (GEngine && lifecycle.bEngine)
        {
            // Handler/World/windowの破棄より先に入力操作とRouter登録を解除する。
            if (!GEngine->ShutdownInputDevices())
            {
                LOG_WARNING("入力deviceの終了に失敗し、所有者破棄時に再試行します");
            }
            GEngine->GetInputRebindCapture().Detach();
            GEngine->GetInputDebugOverlay().Detach();
            GEngine->GetInputMapper().Detach();
            auto *handler = GEngine->GetApplicationHandler();

            if (lifecycle.bRunning)
            {
                GEngine->SetRunning(false);
                lifecycle.bRunning = false;
            }

            // GameModeがResourceを解放する前に最後の描画とGPU使用を完了させる。
            if (lifecycle.bRenderWorld)
            {
                GEngine->GetRenderWorld().WaitForRender();
#if NORVES_BUILD_DEVELOPMENT
                auto& pipelineCache = GPipelineCacheRuntimeState;
                pipelineCache.bFirstVisibleFrameCaptured = GEngine->GetRenderWorld().GetRenderingCoordinator()
                    .TryGetPipelineCreationCountsAtFirstVisibleFrame(pipelineCache.CountsAtFirstVisibleFrame);
#endif
                GEngine->GetRenderWorld().QuiesceAsyncAssetProducersAndWait();
            }
            ReportUnrecordedDeviceLost("GPU の致命的なエラーが記録されないまま終了処理に入りました");
            // Prepare を待ち、GameMode・World・描画資源を片付ける前にセルを解放する。
            GEngine->GetStreamingSystem().Shutdown();
            if (lifecycle.bJobSystem)
            {
                Thread::JobSystem::Get().StopAcceptingTasks();
                Thread::JobSystem::Get().DrainAcceptedFiniteTasks();
            }

            // OnPreShutdown呼び出し
            if (handler && lifecycle.bPreShutdownPending)
            {
                lifecycle.bPreShutdownPending = false;
                try
                {
                    handler->OnPreShutdown();
                }
                catch (...)
                {
                    LOG_ERROR("ApplicationProcessor::Shutdown() - OnPreShutdown threw an exception");
                }
            }
            // GameModeステートマシンを明示シャットダウン（World/RenderWorld/RHI破棄より前）
            // Routine の Leave() が World/RenderResources へアクセスするため、それらが
            // 生存している間に Leave を実行させる必要がある。
            if (lifecycle.bGameMode)
            {
                if (auto *stateMachine = GEngine->GetGameModeStateMachine())
                {
                    stateMachine->Shutdown();
                }
            }

            // ゲームワールドをFinalize
            // SceneQuery clear before World::Finalize() to avoid holding destroyed Entity*
            if (lifecycle.bWorld)
            {
                GEngine->GetSceneQuery().Clear();
                GEngine->GetWorld().Finalize();
                lifecycle.bWorld = false;
            }

            if (lifecycle.bScriptRuntime)
            {
                const EScriptRuntimeResult runtimeShutdownResult =
                    NorvesLib::Core::GEngine.GetScriptRuntime().Shutdown();
                if (runtimeShutdownResult != EScriptRuntimeResult::Success &&
                    runtimeShutdownResult != EScriptRuntimeResult::NotInitialized)
                {
                    LOG_ERROR("ApplicationProcessor::Shutdown() - ScriptRuntime cleanup failed");
                    std::abort();
                }
                lifecycle.bScriptRuntime = false;
            }

            GEngine->GetUiSystem().Shutdown(GEngine->GetRenderResources().Textures());

            if (auto atlas = GEngine->GetDefaultFontAtlas())
            {
                atlas->Shutdown(GEngine->GetRenderResources().Textures());
                GEngine->ResetDefaultFontAtlas();
            }

            // レンダリングシステムをシャットダウン
            if (lifecycle.bRenderWorld)
            {
                GEngine->GetRenderWorld().SetQualityManager(nullptr);
                GEngine->GetRenderWorld().Shutdown();
                lifecycle.bRenderWorld = false;
            }

            // RHI終了（エンジン層の責務）
            if (lifecycle.bDevice)
            {
                ReportUnrecordedDeviceLost("終了処理の最後の GPU の待機で致命的なエラーを受けました");
#if NORVES_BUILD_DEVELOPMENT
                const auto& pipelineCache = GPipelineCacheRuntimeState;
                if (m_Device && pipelineCache.bFirstVisibleFrameCaptured)
                {
                    const auto counts = m_Device->GetPipelineCreationCounts();
                    const auto& firstVisibleFrame = pipelineCache.CountsAtFirstVisibleFrame;
                    const auto graphics = static_cast<unsigned long long>(counts.Graphics - firstVisibleFrame.Graphics);
                    const auto compute = static_cast<unsigned long long>(counts.Compute - firstVisibleFrame.Compute);
                    const auto rt = static_cast<unsigned long long>(counts.RayTracing - firstVisibleFrame.RayTracing);
                    LOG_INFO("PIPELINE_CREATE_AFTER_WARMUP count=%llu graphics=%llu compute=%llu rt=%llu 最初の可視フレームの後の作成呼び出し数",
                             graphics + compute + rt, graphics, compute, rt);

                    if (pipelineCache.bCountsBeforeFirstVisibleFrameCaptured)
                    {
                        const auto& before = pipelineCache.CountsBeforeFirstVisibleFrame;
                        const auto firstGraphics = static_cast<unsigned long long>(firstVisibleFrame.Graphics - before.Graphics);
                        const auto firstCompute = static_cast<unsigned long long>(firstVisibleFrame.Compute - before.Compute);
                        const auto firstRt = static_cast<unsigned long long>(firstVisibleFrame.RayTracing - before.RayTracing);
                        LOG_INFO("PIPELINE_CREATE_FIRST_VISIBLE_FRAME count=%llu graphics=%llu compute=%llu rt=%llu 最初の可視フレームの中の作成呼び出し数（ウォームアップの漏れ）",
                                 firstGraphics + firstCompute + firstRt, firstGraphics, firstCompute, firstRt);
                    }
                }
                else
                {
                    LOG_INFO("PIPELINE_CREATE_AFTER_WARMUP_UNAVAILABLE reason=no_visible_frame");
                }
#endif
                m_Device.reset();
                lifecycle.bDevice = false;
            }
            LOG_INFO("RHI shutdown completed");

            // GameModeステートマシンを解放
            if (lifecycle.bGameMode)
            {
                GEngine->SetGameModeStateMachine(nullptr);
                lifecycle.bGameMode = false;
            }

            // OnShutdown呼び出し
            if (handler && lifecycle.bShutdownPending)
            {
                lifecycle.bShutdownPending = false;
                try
                {
                    handler->OnShutdown();
                }
                catch (...)
                {
                    LOG_ERROR("ApplicationProcessor::Shutdown() - OnShutdown threw an exception");
                }
            }

            // メインウィンドウを解放
            if (lifecycle.bWindow)
            {
                GEngine->SetMainWindow(nullptr);
                lifecycle.bWindow = false;
            }

            // プラットフォームアプリケーションを終了
            auto *platformApp = GEngine->GetPlatformApp();
            if (lifecycle.bPlatform && platformApp)
            {
                platformApp->Shutdown();
            }
            if (lifecycle.bPlatform)
            {
                GEngine->SetPlatformApp(nullptr);
                lifecycle.bPlatform = false;
            }

            // ハンドラを解放
            if (lifecycle.bHandler)
            {
                GEngine->SetApplicationHandler(nullptr);
                lifecycle.bHandler = false;
            }
        }

        // 全consumer・renderer解体後、取得したRegistryだけを最後に終了する。
        if (lifecycle.bSkeletalSession)
        {
            if (!NorvesLib::Core::GEngine.GetSkeletalAssetSession().End())
            {
                NORVES_LOG_ERROR("SkeletalAssets", "骨格sessionの所有を終了できませんでした");
                std::abort();
            }
            lifecycle.bSkeletalSession = false;
        }

        // GEngineを破棄
        if (lifecycle.bEngine)
        {
            if (GEngine && !m_bHasFatalErrorSnapshot)
            {
                try
                {
                    m_bHasFatalErrorSnapshot = GEngine->TryGetFatalErrorInfo(m_FatalErrorSnapshot);
                }
                catch (...)
                {
                    // 写しを作れなくても終了処理を続ける。
                }
            }
#if NORVES_ENABLE_STARTUP_PROFILE
            if (GEngine)
            {
                try
                {
                    GEngine->GetStartupProfile().WriteReport();
                }
                catch (...)
                {
                    LOG_WARNING("起動記録の保存中に例外が発生しました。終了処理を続けます。");
                }
            }
#endif
            DestroyEngine();
            lifecycle.bEngine = false;
        }

        // JobSystemをシャットダウン
        if (lifecycle.bJobSystem)
        {
            Thread::JobSystem::Get().Shutdown();
            lifecycle.bJobSystem = false;
        }

        lifecycle.Processor = nullptr;

        LOG_INFO("ApplicationProcessor::Shutdown() - Shutdown completed");
    }

#if NORVES_ENABLE_STATS
    // BeginFrame でティアと表示設定を反映した後に、倍率の変化と停止理由を記録する。
    struct DynamicResolutionFrame
    {
        float PreviousScale;
        const char* StopReason;
    };

    static DynamicResolutionFrame UpdateDynamicResolution(Rendering::RenderWorld& renderWorld, bool bCapturing, bool bThrottled)
    {
        auto& quality = NorvesLib::Core::GEngine.GetQualityManager();
        auto& coordinator = renderWorld.GetRenderingCoordinator();
        DynamicResolutionFrame frame{coordinator.GetDynamicRenderScale(), nullptr};
        if (bCapturing)
        {
            frame.StopReason = "撮影中です";
        }
        else if (coordinator.GetMainViewRenderer() == Rendering::RenderingMainViewRenderer::PathTracing)
        {
            frame.StopReason = "主ビューがパストレーサーを使っています";
        }
        else if (coordinator.AreGPUTimingSubscriptionsDisabled())
        {
            frame.StopReason = "--no-gpu-timing が指定されています";
        }
        else if (!coordinator.SupportsGPUTimings())
        {
            frame.StopReason = "デバイスが GPU 時間の計測に対応していません";
        }
        quality.SetDynamicResolutionAllowed(frame.StopReason == nullptr);

        Container::VariableArray<Rendering::DynamicResolutionSample> samples;
        if (quality.IsDynamicResolutionActive())
        {
            Container::VariableArray<Rendering::FrameGPUTime> times;
            renderWorld.ConsumeCompletedFrameGPUTimes(times);
            // 背面でフレームレートを落とした間の標本は、復帰後の判断にも使わない。
            if (!bThrottled)
            {
                samples.reserve(times.size());
                for (const auto& time : times)
                {
                    samples.push_back({time.FrameNumber, time.GpuMs});
                }
            }
        }
        const float scale = quality.UpdateDynamicResolution(
            coordinator.GetDisplayRenderScale(), coordinator.GetNextFrameNumber(), samples);
        renderWorld.SetFrameGPUTimeCollectionEnabled(quality.IsDynamicResolutionActive());
        coordinator.SetDynamicRenderScale(scale);
        return frame;
    }

    static void LogDynamicResolutionChange(const Rendering::RenderWorld& renderWorld, const DynamicResolutionFrame& frame)
    {
        const auto& quality = NorvesLib::Core::GEngine.GetQualityManager();
        const float targetGpuMs = quality.GetDynamicResolutionTargetGpuMs();
        if (targetGpuMs > 0.0f && frame.StopReason && !GApplicationLifecycleState.bDynamicResolutionWarningIssued)
        {
            LOG_WARNING("動的解像度を無効にします。%s", frame.StopReason);
            GApplicationLifecycleState.bDynamicResolutionWarningIssued = true;
        }

        const auto& coordinator = renderWorld.GetRenderingCoordinator();
        const float scale = coordinator.GetDynamicRenderScale();
        if (scale == frame.PreviousScale)
        {
            return;
        }
        Rendering::CameraProxy camera;
        Rendering::ViewportRect rect;
        uint32_t width = 0, height = 0;
        if (!coordinator.ResolvePrimarySceneViewport(nullptr, camera, rect, width, height))
        {
            renderWorld.GetResolution(width, height);
            width = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<double>(width) * coordinator.GetRenderScale())));
            height = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<double>(height) * coordinator.GetRenderScale())));
        }
        const float gpuMs = quality.GetDynamicResolutionDecisionGpuMs();
        if (gpuMs > 0.0f)
        {
            LOG_INFO("動的解像度の倍率 %g → %g（判定時の GPU 時間 %g ms、目標 %g ms、内部解像度 %u x %u）",
                     frame.PreviousScale, scale, gpuMs, targetGpuMs, width, height);
        }
        else if (targetGpuMs > 0.0f)
        {
            LOG_INFO("動的解像度の倍率を再設定しました %g → %g（目標 %g ms、内部解像度 %u x %u）",
                     frame.PreviousScale, scale, targetGpuMs, width, height);
        }
        else
        {
            LOG_INFO("目標 GPU 時間がないため動的解像度を停止しました。倍率 %g → %g（内部解像度 %u x %u）",
                     frame.PreviousScale, scale, width, height);
        }
    }
#endif

    void ApplicationProcessor::Tick()
    {
        Diagnostics::SetCrashThreadFrame(Diagnostics::CrashThreadRole::Game, GEngine->GetFrameCount());
        Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "PreUpdate");
#if NORVES_ENABLE_STATS
        const int64_t frameStatsStartTicks = Debug::FrameTimeline::NowTicks();
        GEngine->GetRenderWorld().BeginFrameStats(GEngine->GetFrameCount(), frameStatsStartTicks);
        // Tick の開始時に読み込み中なら、途中で完了しても読み込み処理を含むため、ヒッチ判定から除く。
        if (!GEngine->GetDeterministicCapture().IsSceneReady())
        {
            GEngine->GetRenderWorld().AddFrameStatsFlags(NorvesLib::Debug::FrameStatsFlags::SuppressLoading);
        }
        uint32_t frameStatsFlags = 0u;

        auto &statsManager = Debug::StatsManager::Get();
        // フレームの境目をタイムラインへ付ける(トレースの CSV の有無に関係なく)
        statsManager.GetFrameTimeline().BeginFrame(GEngine->GetFrameCount());
        const bool bTraceActive = statsManager.IsTraceActive();
        std::chrono::high_resolution_clock::time_point gameThreadStartTime;
        if (bTraceActive)
        {
            gameThreadStartTime = std::chrono::high_resolution_clock::now();
        }
#endif

        DeterministicCapture &deterministicCapture = GEngine->GetDeterministicCapture();
        const bool bDeterministicCapture = deterministicCapture.IsEnabled();
        // 起動引数を通らずに決定的な撮影が有効になった場合も 1/60 秒で進める。
        if (bDeterministicCapture &&
            (!m_FixedFrameClock.IsEnabled() ||
             m_FixedFrameClock.GetStepNumeratorNanoseconds() != DeterministicCapture::FixedDeltaNanoseconds ||
             m_FixedFrameClock.GetStepDenominator() != 1))
        {
            m_FixedFrameClock.SetStepNanoseconds(DeterministicCapture::FixedDeltaNanoseconds);
            m_FrameClock->ResetFixedTimeline();
        }
        const int64_t rawDeltaNanoseconds = AcquireFrameDeltaNanoseconds();
        // 上限の待ちの起点にする、このフレームの Tick の開始の実測時刻(steady_clock のナノ秒)
        const int64_t frameStartNanoseconds = m_LastFrameTimeNanoseconds;
        const float deltaTime = ClampVariableDeltaTime(rawDeltaNanoseconds);
        GEngine->SetDeltaTime(deltaTime);
        // 入力はゲーム用100ms clampの前の実dtで評価し、OnUpdateから同frame値を読める。
        {
            // ゲームスレッドの内訳の区間（Ecs の区間の外）
            NorvesLib::Debug::ScopedStat inputScope("GameThread.Input", "GameThread");
            // 入力の評価時だけ再生中の時刻を進め、実測時刻は残す。
            const int64_t inputTime = m_InputReplaySession
                ? m_InputReplaySession->MapInputTimeNanoseconds(m_LastFrameTimeNanoseconds, rawDeltaNanoseconds)
                : m_LastFrameTimeNanoseconds;
            if (!UpdateInputFrame(inputTime, rawDeltaNanoseconds))
            {
                GEngine->GetInputMapper().CancelAll();
                LOG_WARNING("入力actionの評価に失敗したため操作を取り消しました");
            }
        }
        deterministicCapture.AdvanceFrame();

#if NORVES_ENABLE_STATS
        if (bTraceActive)
        {
            statsManager.BeginFrame(GEngine->GetFrameCount(), deltaTime);
        }
#endif

        // 注: BeginFrame()はRun()ループ内でProcessPlatformMessagesの前に呼ばれている

        auto handlerOwner = GEngine->GetApplicationHandlerShared();
        auto* handler = handlerOwner.get();

        // 注: OnUpdate はシミュレーション進行ゲートの影響を受けない。Bridge ポーズ中も
        // 受信フレーム処理（DrainInbound）を回し続ける必要があるため、ここはガードしない。
        auto& skeletalSession = NorvesLib::Core::GEngine.GetSkeletalAssetSession();
        if (m_bWaitForAssetSettle)
        {
            Detail::ObservePendingAssets(HasPendingSkeletalConsumers(skeletalSession, handler),
                                         m_bObservedPendingAssets, m_bAssetSettleBaselineLatched);
        }
        // 段 PreUpdate: 骨格の資産の反映と handler の OnUpdate → スクリプトの前処理
        RunFrameStage(EFrameStage::PreUpdate, deltaTime, handler);
        if (m_bFrameStageAbort)
        {
            Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "Idle");
            return;
        }

        {
            NorvesLib::Debug::ScopedStat simulationScope("GameThread.Simulation", "GameThread");
            TickSimulationAndHaptics(rawDeltaNanoseconds, deltaTime, handler);
        }

        // シミュレーション直後の状態を記録する。
        if (m_InputReplaySession)
        {
            m_InputReplaySession->OnSimulationAdvanced(GEngine->GetWorld());
        }

        // ワールドからSceneViewへProxy同期
        Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "Sync");
        GEngine->GetWorld().SyncToSceneView(
            &GEngine->GetRenderResources().Materials(),
            &GEngine->GetRenderResources().Meshes());
        {
            // Text のグリフと粒子の板を集め、空間に応じて各ビューへ渡す区間
            NorvesLib::Debug::ScopedStat transientScope("GameThread.TransientBoards", "GameThread");
            Container::VariableArray<Rendering::BoardProxy> frameTransient;
            uint32_t width, height;
            GEngine->GetRenderWorld().GetResolution(width, height);
            // UI はシミュレーションのゲートの外で、ゲーム用の上限を掛けない実時間を使い、ポーズ中も更新する。
            const float uiRealDeltaSeconds = rawDeltaNanoseconds > 0
                ? static_cast<float>(static_cast<double>(rawDeltaNanoseconds) * 1e-9)
                : 0.0f;
            GEngine->GetUiSystem().Tick(uiRealDeltaSeconds, width, height);
            GEngine->GetWorld().CollectTransientBoardProxies(frameTransient);
            GEngine->GetUiSystem().AppendBoardProxies(frameTransient);
            GEngine->GetParticleSystem().AppendBoardProxies(frameTransient);
            Rendering::GpuParticleScene gpuParticles;
            GEngine->GetParticleSystem().BuildGpuParticleFrame(gpuParticles);
            GEngine->GetRenderWorld().SetGpuParticleFrame(gpuParticles);
            auto& coordinator = GEngine->GetRenderWorld().GetRenderingCoordinator();
            auto sceneView = coordinator.GetMainSceneView();
            auto canvasView = coordinator.GetCanvasView();
            Rendering::DistributeTransientBoardProxies(frameTransient, sceneView.get(), canvasView.get());
        }
        // SceneQuery は、SyncToSceneView が確定した境界の変化だけを反映する(静止なら更新 0 件)。検査 ECS_SCENEQUERY が有効なら全量と照合する
        {
            // SceneQuery の更新の区間（計測の方針の名前）
            NorvesLib::Debug::ScopedStat sceneQueryScope("Ecs.Sys.SceneQuery", "Ecs");
            GEngine->GetSceneQuery().Update(GEngine->GetWorld());
        }
        {
            NorvesLib::Debug::ScopedStat sceneQueryCheckScope("GameThread.SceneQueryCheck", "GameThread");
            GEngine->GetSceneQuery().RunCheck(GEngine->GetWorld(), GEngine->GetEngineChecks());
        }

        // 段 PostUpdate: スクリプトの後処理 → モジュールの毎フレーム Tick(SyncToSceneView 後・描画前)
        RunFrameStage(EFrameStage::PostUpdate, deltaTime, handler);

        // 描画モジュールの overlay パスを収集(借用ポインタ・非 null のみ)。
        // RenderThread が直接 registry を読まないよう、この集合を書き込み中パケットへ焼く。
        // 撮影時は overlay（ImGui）を最終出力へ載せない。ただし overlay が画面の本体のモジュール
        // （ランチャー）は WantsOverlayInCapture で載せる。
        Container::VariableArray<Rendering::IViewPass *> overlayPasses;
        for (Module::IRenderModule *renderModule : Module::GetModuleRegistry().GetRenderModules())
        {
            if (!renderModule || (!m_CapturePngPath.empty() && !renderModule->WantsOverlayInCapture()))
            {
                continue;
            }
            if (Rendering::IViewPass *overlayPass = renderModule->GetOverlayPass())
            {
                overlayPasses.push_back(overlayPass);
            }
        }

#if NORVES_BUILD_DEVELOPMENT
        Diagnostics::TickDebugCrash(GEngine->GetFrameCount());
        if (Rendering::IViewPass *overlayPass = Diagnostics::GetDebugCrashOverlayPass())
        {
            overlayPasses.push_back(overlayPass);
        }

        {
            auto& debugDraw = NorvesLib::Core::GEngine.GetDebugDraw();
            // 草の可視化（Grass が有効なときだけ）。間引きの中心（フリーカメラの位置。無ければ主カメラの位置）の周りを描く
            if (debugDraw.IsVisEnabled(NorvesLib::Debug::VisFlag::Grass))
            {
                if (const Vegetation::GrassField* grassField = GEngine->GetVegetation().GetGrassField())
                {
                    ::NorvesLib::Math::Vector3 center;
                    if (!debugDraw.TryGetCullOrigin(center))
                    {
                        const Rendering::CameraProxy& camera =
                            GEngine->GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
                        center = ::NorvesLib::Math::Vector3(camera.PositionX, camera.PositionY, camera.PositionZ);
                    }
                    (void)NorvesLib::Debug::SubmitGrassDebug(*grassField, center, debugDraw);
                }
            }
            // 数秒残すデバッグの線を、RenderingCoordinator が FramePacket へ写す前に今のフレームの列へ積む
            // （寿命は World の秒で減らすので、ポーズの間は残る）
            debugDraw.TickPersistent(GEngine->GetTimeSystem().GetFrameTimes().World);
        }
#endif

        // OnPreRender呼び出し
        if (handler)
        {
            handler->OnPreRender();
        }

        const DisplaySettings& display = GEngine->GetDisplaySettings();
        // 撮影の間は、窓の前後や最小化に左右されないよう間引かず描画も飛ばさない
        const bool bCapturing = bDeterministicCapture || !m_CapturePngPath.empty();
        const bool bForeground = bCapturing || !m_HasWindowInputFocus || m_WindowInputFocused;
        const Detail::BackgroundFramePolicy pacing = Detail::SelectBackgroundFramePolicy(
            bForeground, m_bFramePacingMinimized && !bCapturing,
            display.FrameRateLimit, display.BackgroundFrameRateLimit, display.MinimizedWaitMilliseconds);
#if NORVES_ENABLE_STATS
        // 後で表示設定が変わっても判定がずれないよう、方針を決めた直後に判定する。
        // 最小化中や背面での意図した待ちが FrameMs に入るため、ヒッチ判定と中央値の計算から除く。
        // SuppressExplicit は SuppressMask に含まれるため、BuildSnapshot の分位点の計算からも除かれる。
        if (pacing.bSkipRender || pacing.FrameRateLimit != display.FrameRateLimit)
        {
            frameStatsFlags |= NorvesLib::Debug::FrameStatsFlags::SuppressExplicit;
        }
#endif

        bool bRenderedExitReached = false;
        uint64_t renderedFrameCount = 0;
        // 描画処理
        {
            auto &renderWorld = GEngine->GetRenderWorld();
            if (renderWorld.IsInitialized() && !pacing.bSkipRender)
            {
                // 撮影では決定的かどうかに関わらず、GameMode が読み込み後の組み立て（大きな球の生成など）を終えて
                // SceneReady になるまでを読み込み中として数える。
                const bool bSceneAssembling = !deterministicCapture.IsSceneReady();
#if NORVES_ENABLE_STATS
                if (bSceneAssembling)
                {
                    frameStatsFlags |= NorvesLib::Debug::FrameStatsFlags::SuppressLoading;
                }
                if (renderWorld.HasPendingAsyncAssets())
                {
                    frameStatsFlags |= NorvesLib::Debug::FrameStatsFlags::LabelStreaming;
                }
                if (HasPendingSkeletalConsumers(skeletalSession, handler))
                {
                    frameStatsFlags |= NorvesLib::Debug::FrameStatsFlags::LabelSkeletalPending;
                }
#endif
                if (m_bWaitForAssetSettle)
                {
                    Detail::ObservePendingAssets(renderWorld.HasPendingAsyncAssets() ||
                                                     HasPendingSkeletalConsumers(skeletalSession, handler) ||
                                                     bSceneAssembling,
                                                 m_bObservedPendingAssets, m_bAssetSettleBaselineLatched);
                }
                Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "Render");
                try
                {
                    {
                        // 描画の受け渡し（パケットの確保・待ち・投入）の区間
                        NorvesLib::Debug::ScopedStat beginFrameScope("GameThread.RenderWorld.BeginFrame", "GameThread");
                        if (m_FixedFrameClock.IsEnabled() && !bDeterministicCapture)
                        {
                            renderWorld.SetFixedFrameTime(
                                m_FrameClock->GetFixedTimelineDeltaSeconds(m_FixedFrameClock),
                                m_FrameClock->GetFixedTimelineTotalSeconds(m_FixedFrameClock));
                        }
#if NORVES_ENABLE_STATS
                        const auto resolution = UpdateDynamicResolution(
                            renderWorld, bCapturing, pacing.FrameRateLimit != display.FrameRateLimit);
#endif
                        renderWorld.BeginFrame();
#if NORVES_ENABLE_STATS
                        // ティアと表示設定を適用した後の目標と倍率を使う。
                        LogDynamicResolutionChange(renderWorld, resolution);
#endif
                    }
                    // BeginFrame で書き込み中パケットが確保された後に overlay 集合を載せる
                    // (同一フレームで RenderFrame が消費・1 フレーム遅延なし)。空なら完全 no-op。
                    renderWorld.GetRenderingCoordinator().SetOverlayPassesForNextFrame(
                        Container::Span<Rendering::IViewPass *>(overlayPasses.data(), overlayPasses.size()));
                    {
                        NorvesLib::Debug::ScopedStat renderScope("GameThread.RenderWorld.Render", "GameThread");
                        renderWorld.Render();
                    }
                    {
                        NorvesLib::Debug::ScopedStat endFrameScope("GameThread.RenderWorld.EndFrame", "GameThread");
                        renderWorld.EndFrame();
                    }
                }
                catch (const std::exception& exception)
                {
                    GEngine->ReportFatalError(&exception, exception.what());
                    return;
                }
                catch (...)
                {
                    GEngine->ReportFatalError(nullptr, "不明な例外");
                    return;
                }
                RHI::DeviceLostKind kind{};
                if (m_Device && m_Device->TryGetFatalResultKind(kind))
                {
                    FatalErrorInfo fatalError;
                    if (!GEngine->TryGetFatalErrorInfo(fatalError))
                    {
                        if (m_bDeviceLostAwaitingReport)
                        {
                            ReportUnrecordedDeviceLost("GPU の致命的なエラーが例外として届かないまま次のフレームに入りました");
                            return;
                        }

                        // 描画スレッドが実際の例外の文言で先に記録できるよう、次のフレームまで待つ。
                        m_bDeviceLostAwaitingReport = true;
                    }
                }
                renderedFrameCount = renderWorld.GetRenderedFrameCount();
                if (m_ExitAfterRenderedFrames > 0)
                {
                    if (m_bWaitForAssetSettle)
                    {
                        const bool bWasLatched = m_bAssetSettleBaselineLatched;
                        const uint64_t previousBaseline = m_AssetSettleRenderedBaseline;
                        bRenderedExitReached = Detail::EvaluateSettledRenderedExit(
                            renderWorld.HasPendingAsyncAssets() ||
                                HasPendingSkeletalConsumers(skeletalSession, handler) || bSceneAssembling,
                            renderedFrameCount, m_ExitAfterRenderedFrames, m_bObservedPendingAssets,
                            m_bAssetSettleBaselineLatched, m_AssetSettleRenderedBaseline);
                        if (m_bAssetSettleBaselineLatched &&
                            (!bWasLatched || previousBaseline != m_AssetSettleRenderedBaseline))
                        {
                            LOG_INFO("ApplicationProcessor asset settle baseline rendered=%llu",
                                     static_cast<unsigned long long>(m_AssetSettleRenderedBaseline));
                            if (bDeterministicCapture)
                            {
                                // 読み込み完了の時点から、時間・TAA・RTGI・自動露出を数え直す（次のフレームが 0 番）。
                                deterministicCapture.BeginEpoch();
                                renderWorld.BeginDeterministicEpoch();
                                LOG_INFO("ApplicationProcessor capture_deterministic "
                                         "epoch begin rendered=%llu",
                                         static_cast<unsigned long long>(renderedFrameCount));
                            }
                        }
                    }
                    else
                    {
                        bRenderedExitReached = renderedFrameCount >= m_ExitAfterRenderedFrames;
                    }
                }

                // 撮影: 終了条件に達したフレームで最終出力（overlay後のBackBuffer）の取得を要求し、
                // HDR は EXR、SDR は PNG で保存してから終了する。
                if (!m_CapturePngPath.empty())
                {
                    if (!m_bCaptureRequested && bRenderedExitReached)
                    {
                        Rendering::FrameCaptureRequest captureRequest;
                        captureRequest.SourceKind = Rendering::FrameCaptureSourceKind::BackBuffer;
                        captureRequest.bIncludeSceneColor = m_bCaptureHdr;
                        captureRequest.bIncludeAov = m_bCaptureAov;
                        if (renderWorld.RequestFrameCapture(captureRequest).IsAccepted())
                        {
                            m_bCaptureRequested = true;
                            m_CaptureRequestedRenderedFrame = renderedFrameCount;
                            LOG_INFO("ApplicationProcessor capture_png requested rendered=%llu",
                                     static_cast<unsigned long long>(renderedFrameCount));
                        }
                        else
                        {
                            LOG_ERROR("ApplicationProcessor capture_png failed: capture request rejected");
                            GEngine->RequestExit(1);
                        }
                    }
                    else if (m_bCaptureRequested)
                    {
                        Rendering::CapturedFrame capturedFrame;
                        if (renderWorld.TryConsumeCapturedFrame(capturedFrame))
                        {
                            const bool bHdrPresentation = Rendering::IsHdrPresentationCapture(capturedFrame);
                            const String capturePath = bHdrPresentation
                                ? Rendering::MakeHdrCapturePath(m_CapturePngPath)
                                : m_CapturePngPath;
                            const bool bBackBufferSaved = bHdrPresentation
                                ? Rendering::WriteCapturedFrameExr(capturedFrame, capturePath)
                                : SaveCapturedFramePng(capturedFrame, capturePath);
                            if (bBackBufferSaved)
                            {
                                LOG_INFO("ApplicationProcessor capture_backbuffer saved format=%s path=\"%s\"",
                                         bHdrPresentation ? "EXR" : "PNG", capturePath.c_str());
                            }
                            else
                            {
                                LOG_ERROR("ApplicationProcessor capture_backbuffer failed format=%s path=\"%s\"",
                                          bHdrPresentation ? "EXR" : "PNG", capturePath.c_str());
                            }
                            const bool bHdrSaved =
                                !m_bCaptureHdr || Rendering::SaveCapturedSceneColorHdr(capturedFrame, m_CapturePngPath);
                            const bool bAovSaved =
                                !m_bCaptureAov || Rendering::SaveCapturedAov(capturedFrame, m_CapturePngPath, &m_CaptureAovExport);
                            if (m_bCaptureAov)
                            {
                                if (bAovSaved)
                                {
                                    LOG_INFO("ApplicationProcessor capture_aov saved frame=%llu width=%u height=%u",
                                             static_cast<unsigned long long>(capturedFrame.FrameNumber),
                                             capturedFrame.Aov.Surface.Width,
                                             capturedFrame.Aov.Surface.Height);
                                }
                                else
                                {
                                    LOG_ERROR("ApplicationProcessor capture_aov failed: status=%s aov=%d",
                                              Rendering::GetFrameCaptureResultStatusName(capturedFrame.Status),
                                              capturedFrame.Aov.bValid ? 1 : 0);
                                }
                            }
                            if (m_bCaptureHdr)
                            {
                                if (bHdrSaved)
                                {
                                    LOG_INFO("ApplicationProcessor capture_hdr saved frame=%llu width=%u height=%u pre_exposure=%g",
                                             static_cast<unsigned long long>(capturedFrame.FrameNumber),
                                             capturedFrame.SceneColor.Width,
                                             capturedFrame.SceneColor.Height,
                                             static_cast<double>(capturedFrame.SceneColor.PreExposure));
                                }
                                else
                                {
                                    LOG_ERROR("ApplicationProcessor capture_hdr failed: status=%s scene_color=%d format=%u",
                                              Rendering::GetFrameCaptureResultStatusName(capturedFrame.Status),
                                              capturedFrame.SceneColor.bValid ? 1 : 0,
                                              static_cast<unsigned int>(capturedFrame.SceneColor.Format));
                                }
                            }
                            const bool bCaptureSaved = bBackBufferSaved && bHdrSaved && bAovSaved;
                            if (!bHdrPresentation && bCaptureSaved)
                            {
                                LOG_INFO("ApplicationProcessor capture_png saved frame=%llu width=%u height=%u",
                                         static_cast<unsigned long long>(capturedFrame.FrameNumber),
                                         capturedFrame.Width,
                                         capturedFrame.Height);
                            }
                            else if (!bHdrPresentation)
                            {
                                LOG_ERROR("ApplicationProcessor capture_png failed: status=%u format=%u width=%u height=%u",
                                          static_cast<unsigned int>(capturedFrame.Status),
                                          static_cast<unsigned int>(capturedFrame.Format),
                                          capturedFrame.Width,
                                          capturedFrame.Height);
                            }
                            if (bCaptureSaved)
                            {
                                LogFramePacing(renderWorld);
                            }
                            GEngine->RequestExit(bCaptureSaved ? 0 : 1);
                        }
                        else if (renderedFrameCount - m_CaptureRequestedRenderedFrame >
                                 kCapturePngResultTimeoutRenderedFrames)
                        {
                            LOG_ERROR("ApplicationProcessor capture_png failed: no result within %llu rendered frames",
                                      static_cast<unsigned long long>(kCapturePngResultTimeoutRenderedFrames));
                            GEngine->RequestExit(1);
                        }
                    }
                    bRenderedExitReached = false;
                }
            }
            else if (pacing.bSkipRender)
            {
                // デバッグの線は描画時にだけ消えるため、最小化の間に積もらないようここで消す。
                NorvesLib::Core::GEngine.GetDebugDraw().Clear();
            }
        }

        // OnPostRender呼び出し
        if (handler)
        {
            handler->OnPostRender();
        }

        // フレームカウントをインクリメント
        GEngine->IncrementFrameCount();
        if (m_ExitAfterFrames > 0 && GEngine->GetFrameCount() >= m_ExitAfterFrames)
        {
            LOG_INFO_F("ApplicationProcessor::Tick() - exit-after-frames reached frame=%llu target=%llu",
                       static_cast<unsigned long long>(GEngine->GetFrameCount()),
                       static_cast<unsigned long long>(m_ExitAfterFrames));
            LogFramePacing(GEngine->GetRenderWorld());
            GEngine->RequestExit(0);
        }
        else if (bRenderedExitReached)
        {
            LOG_INFO("ApplicationProcessor::Tick() - exit-after-rendered-frames reached rendered=%llu baseline=%llu target=%llu",
                     static_cast<unsigned long long>(renderedFrameCount),
                     static_cast<unsigned long long>(m_AssetSettleRenderedBaseline),
                     static_cast<unsigned long long>(m_ExitAfterRenderedFrames));
            LogFramePacing(GEngine->GetRenderWorld());
            GEngine->RequestExit(0);
        }

        // 入力システムのフレーム終了
        GEngine->GetInputSystem().EndFrame();

        if (m_Device)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now - GPipelineCacheRuntimeState.LastSaveTime >= kPipelineCacheSaveInterval)
            {
                m_Device->SavePipelineCache(NorvesLib::RHI::PipelineCacheSavePolicy::OnlyIfGrown);
                GPipelineCacheRuntimeState.LastSaveTime = now;
            }
        }

#if NORVES_ENABLE_STATS
        if (bTraceActive)
        {
            auto gameThreadEndTime = std::chrono::high_resolution_clock::now();
            const float gameThreadTimeMs =
                std::chrono::duration<float, std::milli>(gameThreadEndTime - gameThreadStartTime).count();
            statsManager.SetGameThreadTimeMs(gameThreadTimeMs);
            statsManager.EndFrame();
        }
        const float gtMs = static_cast<float>(
            static_cast<double>(Debug::FrameTimeline::NowTicks() - frameStatsStartTicks) * 1000.0 /
            static_cast<double>(Debug::FrameTimeline::TicksPerSecond()));
        GEngine->GetRenderWorld().EndFrameStats(gtMs, frameStatsFlags);
#endif

        // フレームの終わりで、上限の予定の時刻まで待つ。最小化の間は描画を飛ばした代わりに、
        // メッセージが届くまで最長で設定の時間だけ待つ（Tick は回し続ける）。
        if (!GEngine->IsExitRequested())
        {
            if (pacing.bSkipRender)
            {
                m_FramePacer->Reset();
                if (pacing.MinimizedWaitMilliseconds > 0)
                {
                    (void)Platform::WaitForPlatformMessages(pacing.MinimizedWaitMilliseconds);
                }
            }
            else
            {
                m_FramePacer->SetFrameRateLimit(pacing.FrameRateLimit);
                const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                const int64_t target = m_FramePacer->AdvanceTarget(frameStartNanoseconds, now);
                if (target > now)
                {
                    Platform::PreciseSleepUntil(target, Detail::FramePacerSpinTailNanoseconds);
                }
            }
        }
        Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "Idle");
    }

    // この接続が所有する 1 件だけを積み外す。理由の変更通知は同期なので、先に所有状態を更新する。
    static void SetWindowPause(Engine& engine, EPauseReason reason, bool requested, bool& held)
    {
        if (requested == held)
        {
            return;
        }
        held = requested;
        auto& state = engine.GetSimulationPauseState();
        if (requested ? state.Push(reason) : state.Pop(reason))
        {
            LOG_INFO("WINDOW_PAUSE reason=%s op=%s 窓のポーズ理由を更新しました",
                     reason == EPauseReason::FocusLost ? "FocusLost" : "Minimized", requested ? "push" : "pop");
        }
        else
        {
            held = false;
        }
    }

    void ApplicationProcessor::ConnectInputWindow(Container::TSharedPtr<NorvesLib::IWindow> window)
    {
        DisconnectInputWindow();
        if(!GEngine || !window) return;
        m_InputWindow = std::move(window);
        m_InputEngine = GEngine;
        m_InputFocusSubscription.Bind(this, &ApplicationProcessor::OnRealWindowInputFocusChanged);
        m_InputWindow->OnInputFocusChanged().Add(m_InputFocusSubscription);
        m_MinimizedSubscription.Bind(this, &ApplicationProcessor::OnRealWindowMinimizedChanged);
        m_InputWindow->OnMinimizedChanged().Add(m_MinimizedSubscription);
        OnRealWindowMinimizedChanged(m_InputWindow->IsMinimized());
        OnRealWindowInputFocusChanged(m_InputWindow->IsInputFocused());
        if(!m_InputWindow->SetRawMouseEnabled(true))
            LOG_WARNING("Raw mouseを登録できないためlegacy入力で起動します");
    }

    void ApplicationProcessor::DisconnectInputWindow()
    {
        m_PendingRouterInputFocus.clear();
        if (GEngine && GEngine == m_InputEngine)
        {
            GEngine->GetInputRebindCapture().Abort();
            QueueInputDeviceFocus(false, m_ApplyingInputDeviceFocus || !GEngine->CanUpdateInputDeviceFocus());
        }
        if(m_InputWindow)
        {
            (void)m_InputWindow->SetCursorMode(ECursorMode::Normal);
            (void)m_InputWindow->SetRawMouseEnabled(false);
            m_InputWindow->SetInputSuppressed(false);
            m_InputWindow->OnInputFocusChanged().Remove(m_InputFocusSubscription);
            m_InputWindow->OnMinimizedChanged().Remove(m_MinimizedSubscription);
        }
        m_InputFocusSubscription.Clear();
        m_MinimizedSubscription.Clear();
        auto* sourceEngine = m_InputEngine;
        bool heldFocusLost = m_bFocusLostPause;
        bool heldMinimized = m_bMinimizedPause;
        m_bFocusLostPause = false;
        m_bMinimizedPause = false;
        m_bEverFocused = false;
        m_bRealInputFocused = false;
        m_bDisplayHdrRefreshPending = false;
        m_bRealMinimized = false;
        m_bSimulatedFocusLoss = false;
        m_bSimulatedMinimize = false;
        m_PendingMinimized.clear();
        m_bMinimizedQueueOverflow = false;
        m_bLastMinimized = false;
        m_bCloseDeferred = false;
        m_CloseDeferredAtNanoseconds = 0;
        m_InputWindow.reset();m_InputEngine=nullptr;m_PendingInputFocus.clear();m_HasInputFocus=false;
        m_HasWindowInputFocus = false;
        ++m_InputFocusConnectionSerial;
        if (sourceEngine && GEngine == sourceEngine)
        {
            SetWindowPause(*sourceEngine, EPauseReason::FocusLost, false, heldFocusLost);
            if (GEngine == sourceEngine)
            {
                SetWindowPause(*sourceEngine, EPauseReason::Minimized, false, heldMinimized);
            }
        }
    }

    void ApplicationProcessor::OnRealWindowInputFocusChanged(bool focused)
    {
        if (!GEngine || GEngine != m_InputEngine || !m_InputWindow || GEngine->GetMainWindow() != m_InputWindow.get())
        {
            return;
        }
        // OS の SDR の白の変更は窓に通知されないので、前面に戻ったときにも取り直す。
        if (m_HasWindowInputFocus && focused && !m_bRealInputFocused)
        {
            m_bDisplayHdrRefreshPending = true;
        }
        m_bRealInputFocused = focused;
        if (focused) m_bEverFocused = true;
        OnWindowInputFocusChanged(m_bRealInputFocused && !m_bSimulatedFocusLoss);
    }

    void ApplicationProcessor::OnRealWindowMinimizedChanged(bool minimized) noexcept
    {
        if (!GEngine || GEngine != m_InputEngine || !m_InputWindow || GEngine->GetMainWindow() != m_InputWindow.get())
        {
            return;
        }
        m_bRealMinimized = minimized;
        OnWindowMinimizedChanged(m_bRealMinimized || m_bSimulatedMinimize);
    }

    void ApplicationProcessor::OnWindowMinimizedChanged(bool minimized) noexcept
    {
        if (!GEngine || GEngine != m_InputEngine || !m_InputWindow || GEngine->GetMainWindow() != m_InputWindow.get())
        {
            return;
        }
        m_bLastMinimized = minimized;
        if (!m_bMinimizedQueueOverflow)
        {
            try
            {
                m_PendingMinimized.push_back(minimized);
            }
            catch (...)
            {
                // OS の通知から例外を出さず、確保済みの通知の後に少なくとも最後の状態を反映する。
                m_bMinimizedQueueOverflow = true;
            }
        }
    }

    bool ApplicationProcessor::IsInputWindowConnected() const
    {
        return GEngine && GEngine == m_InputEngine && m_InputWindow &&
               GEngine->GetMainWindow() == m_InputWindow.get();
    }

    void ApplicationProcessor::OnWindowInputFocusChanged(bool focused)
    {
        if (!IsInputWindowConnected()) return;
        const bool bWindowFocusChanged = !m_HasWindowInputFocus || m_WindowInputFocused != focused;
        m_HasWindowInputFocus = true;
        m_WindowInputFocused = focused;
        ApplyEffectiveInputFocus(bWindowFocusChanged);
    }

    void ApplicationProcessor::SetInputReplayFocusOverride(bool active)
    {
        if (m_bInputReplayFocusOverride == active) return;
        m_bInputReplayFocusOverride = active;
        if (m_HasWindowInputFocus && IsInputWindowConnected())
        {
            ApplyEffectiveInputFocus(false);
        }
    }

    void ApplicationProcessor::ApplyEffectiveInputFocus(bool bWindowFocusChanged)
    {
        const bool focused = m_bInputReplayFocusOverride || m_WindowInputFocused;
        const bool evalChanged = !(m_HasInputFocus && m_InputFocused == focused);
        if (!evalChanged)
        {
            if (bWindowFocusChanged)
            {
                QueueInputDeviceFocus(m_WindowInputFocused, false);
            }
            return;
        }

        m_HasInputFocus = true;
        m_InputFocused = focused;
        GEngine->GetInputMapper().SetFocused(focused);
        GEngine->GetInputSystem().SetInputFocused(focused);
        if (!focused)
        {
            // 入力値はすぐに中立に戻し、監視先への通知は機器のフォーカス適用時に一度だけ行う。
            GEngine->GetInputSystem().DeferReleaseAll();
        }
        // 通知中に次の変更が起きても順序を保てるように、先に記録する。
        m_PendingInputFocus.push_back(focused);
        QueueInputDeviceFocus(m_WindowInputFocused, !focused, true, focused);
    }

    void ApplicationProcessor::QueueInputDeviceFocus(bool deviceFocused, bool resetOperations, bool notifyRouter, bool routerFocused)
    {
        if (!GEngine)
        {
            return;
        }
        if (m_PendingInputDeviceFocusEngine && m_PendingInputDeviceFocusEngine != GEngine)
        {
            m_PendingInputDeviceFocusLoss = false;
            m_PendingInputDeviceFocusReset = false;
            m_PendingRouterInputFocus.clear();
        }
        if (m_HasPendingInputDeviceFocus && m_PendingInputDeviceFocusSerial != m_InputFocusConnectionSerial)
        {
            m_PendingRouterInputFocus.clear();
        }
        m_PendingInputDeviceFocusEngine = GEngine;
        m_PendingInputDeviceFocusSerial = m_InputFocusConnectionSerial;
        if (notifyRouter)
        {
            m_PendingRouterInputFocus.push_back(routerFocused);
        }
        m_HasPendingInputDeviceFocus = true;
        m_PendingInputDeviceFocus = deviceFocused;
        m_PendingInputDeviceFocusLoss = m_PendingInputDeviceFocusLoss || !deviceFocused;
        m_PendingInputDeviceFocusReset = m_PendingInputDeviceFocusReset || resetOperations;
        (void)ApplyPendingInputDeviceFocus();
    }
    bool ApplicationProcessor::ApplyPendingInputDeviceFocus()
    {
        if (!m_HasPendingInputDeviceFocus)
        {
            return true;
        }
        if (m_ApplyingInputDeviceFocus)
        {
            return false;
        }
        auto* engine = m_PendingInputDeviceFocusEngine;
        if (!GEngine || GEngine != engine)
        {
            m_HasPendingInputDeviceFocus = false;
            m_PendingInputDeviceFocusEngine = nullptr;
            m_PendingInputDeviceFocusLoss = false;
            m_PendingInputDeviceFocusReset = false;
            m_PendingRouterInputFocus.clear();
            return false;
        }
        if (!engine->CanUpdateInputDeviceFocus())
        {
            return false;
        }
        struct ApplyGuard
        {
            explicit ApplyGuard(bool& applying) : Applying(applying) { Applying = true; }
            ~ApplyGuard() { Applying = false; }
            bool& Applying;
        } guard(m_ApplyingInputDeviceFocus);
        // 対象batchをcallbackより先に取り出す。途中の新通知は次batchへ残す。
        const bool lostFocus = m_PendingInputDeviceFocusLoss;
        const bool targetFocus = m_PendingInputDeviceFocus;
        const bool reset = m_PendingInputDeviceFocusReset;
        const auto connectionSerial = m_PendingInputDeviceFocusSerial;
        Container::VariableArray<bool> routerFocus;
        routerFocus.swap(m_PendingRouterInputFocus);
        m_HasPendingInputDeviceFocus = false;
        m_PendingInputDeviceFocusEngine = nullptr;
        m_PendingInputDeviceFocusLoss = false;
        m_PendingInputDeviceFocusReset = false;
        const auto applyFocus = [this, engine](bool devicesFocused)
        {
            const bool inputFocused = m_bInputReplayFocusOverride && m_HasInputFocus ? m_InputFocused : devicesFocused;
            (void)engine->SetInputDevicesFocused(devicesFocused, inputFocused);
        };
        // 同じポーリング中に復帰しても、振動を止めてから機器の基準を取り直す。
        if (lostFocus)
        {
            applyFocus(false);
        }
        if (targetFocus || !lostFocus)
        {
            applyFocus(targetFocus);
        }
        if (reset)
        {
            // 喪失後に同じpollの残りslotから入った値も、安全な配送外で取り消す。
            engine->GetInputMapper().CancelAll();
            engine->GetInputSystem().ReleaseAll();
        }
        for (bool focused : routerFocus)
        {
            if (GEngine != engine || m_InputFocusConnectionSerial != connectionSerial)
            {
                break;
            }
            engine->GetInputRouter().NotifyInputFocusChanged(focused);
        }
        return !m_HasPendingInputDeviceFocus;
    }

    bool ApplicationProcessor::SynchronizeInputCursorMode()
    {
        if(!GEngine) return false;
        const auto window=GEngine->GetMainWindowShared();
        if(!window) return true;
        const auto requested = GEngine->GetInputMapper().GetRequestedCursorMode();
        const auto *handler = GEngine->GetApplicationHandler();
        const bool success = window->SetCursorMode(handler ? handler->ResolveCursorMode(requested) : requested);
        if(!success && !m_CursorFailureWarned) LOG_WARNING("カーソルmodeを適用できません。次frameで再試行します");
        m_CursorFailureWarned=!success;
        return success;
    }

    void ApplicationProcessor::DispatchInputFocusEvents()
    {
        if(!GEngine || GEngine!=m_InputEngine || !m_InputWindow ||
            GEngine->GetMainWindow()!=m_InputWindow.get())
        {
            m_PendingInputFocus.clear();return;
        }
        if(m_DispatchingInputFocus) return;
        struct DispatchGuard
        {
            bool& Active;
            explicit DispatchGuard(bool& active):Active(active) { Active=true; }
            ~DispatchGuard() { Active=false; }
        } guard(m_DispatchingInputFocus);
        const auto sourceWindow=m_InputWindow;
        auto* sourceEngine=m_InputEngine;
        m_bPauseOnFocusLoss = sourceEngine->GetDisplaySettings().bPauseOnFocusLoss;
        const auto sourceSerial=m_InputFocusConnectionSerial;
        Container::VariableArray<bool> pending;
        pending.swap(m_PendingInputFocus);
        const auto handler=GEngine->GetApplicationHandlerShared();
        const auto sameConnection = [&] {
            return GEngine == sourceEngine && m_InputFocusConnectionSerial == sourceSerial &&
                   sourceEngine->GetMainWindow() == sourceWindow.get();
        };
        for(bool focused : pending)
        {
            if (!sameConnection()) break;
            SetWindowPause(*sourceEngine, EPauseReason::FocusLost,
                           !focused && m_bPauseOnFocusLoss && (m_bEverFocused || m_bSimulatedFocusLoss), m_bFocusLostPause);
            if (!sameConnection()) break;
            if (!handler) continue;
            if(focused) handler->OnFocusGained();
            else handler->OnFocusLost();
        }
        if (sameConnection())
        {
            const bool pause = m_HasInputFocus && !m_InputFocused && m_bPauseOnFocusLoss &&
                               (m_bEverFocused || m_bSimulatedFocusLoss);
            SetWindowPause(*sourceEngine, EPauseReason::FocusLost, pause, m_bFocusLostPause);
        }
    }

    void ApplicationProcessor::DispatchMinimizedEvents()
    {
        if (m_PendingMinimized.empty() && !m_bMinimizedQueueOverflow)
        {
            return;
        }
        Container::VariableArray<bool> pending;
        pending.swap(m_PendingMinimized);
        const bool overflow = m_bMinimizedQueueOverflow;
        const bool lastMinimized = m_bLastMinimized;
        m_bMinimizedQueueOverflow = false;
        auto* sourceEngine = m_InputEngine;
        const auto serial = m_InputFocusConnectionSerial;
        const auto sameConnection = [&] {
            return sourceEngine && GEngine == sourceEngine && serial == m_InputFocusConnectionSerial &&
                   m_InputWindow && sourceEngine->GetMainWindow() == m_InputWindow.get();
        };
        for (bool minimized : pending)
        {
            if (!sameConnection()) return;
            SetWindowPause(*sourceEngine, EPauseReason::Minimized, minimized, m_bMinimizedPause);
        }
        if (overflow && sameConnection())
        {
            SetWindowPause(*sourceEngine, EPauseReason::Minimized, lastMinimized, m_bMinimizedPause);
        }
    }

    ApplicationProcessor::ECloseRequestOutcome ApplicationProcessor::HandleCloseRequest(
        Engine* sourceEngine, int64_t requestedAtNanoseconds)
    {
        if (m_bCloseDeferred && (m_CloseRequestForceExitNanoseconds == 0 ||
            requestedAtNanoseconds - m_CloseDeferredAtNanoseconds <= m_CloseRequestForceExitNanoseconds))
        {
            sourceEngine->RequestExit(0);
            return ECloseRequestOutcome::Forced;
        }
        m_bCloseDeferred = false;
        const auto serial = m_InputFocusConnectionSerial;
        const auto handler = sourceEngine->GetApplicationHandlerShared();
        const auto response = handler ? handler->OnCloseRequested() : Application::ECloseRequestResponse::AllowExit;
        if (GEngine != sourceEngine) return ECloseRequestOutcome::Ignored;
        if (response == Application::ECloseRequestResponse::AllowExit)
        {
            sourceEngine->RequestExit(0);
            return ECloseRequestOutcome::Allowed;
        }
        else if (serial == m_InputFocusConnectionSerial)
        {
            m_CloseDeferredAtNanoseconds = requestedAtNanoseconds;
            m_bCloseDeferred = true;
            return ECloseRequestOutcome::Deferred;
        }
        return ECloseRequestOutcome::Ignored;
    }

    bool ApplicationProcessor::ProcessPlatformMessages()
    {
        auto* sourceEngine=GEngine;
        auto* platformApp=sourceEngine ? sourceEngine->GetPlatformApp() : nullptr;
        bool exitRequested=false;int exitCode=0;
        uint32_t closeRequestCount = 0;
        const auto hasPendingMinimize = [this] {
            // 通知を保存できなかった場合は、最小化を見落とさないようにする。
            if (m_bMinimizedQueueOverflow) return true;
            for (bool minimized : m_PendingMinimized)
            {
                if (minimized) return true;
            }
            return false;
        };
        bool bMinimizeSeen = false;
        bool bClientSizeSent = false;
        if(platformApp)
        {
            platformApp->PumpMessages();
            if (GEngine != sourceEngine) return false;
            bMinimizeSeen = hasPendingMinimize();
            // 窓の移動・大きさの変更やメニューのモーダルのループは PumpMessages の中で回り、その間フレームは止まる。
            // 窓がループの終わりを伝えたら、止まっていた時間を次のフレームの経過時間に入れない。
            auto* mainWindow = sourceEngine->GetMainWindow();
            if (mainWindow && mainWindow->ConsumeModalLoopExits() > 0)
            {
                ResetFrameClock();
                LOG_INFO("FRAME_CLOCK_RESET reason=modal_loop 窓の移動・大きさの変更またはメニューの操作が終わったのでフレームの時計を合わせ直しました");
            }
            if (mainWindow && mainWindow->ConsumeDisplayEnvironmentChanges() > 0)
            {
                m_bDisplayHdrRefreshPending = true;
            }
            closeRequestCount = platformApp->ConsumeCloseRequests();
            // WM_SIZE・WM_DPICHANGED で変わったクライアント領域の物理 px を描画へ渡す。同じ寸法なら RenderWorld::Resize は何もしない。
            // 前のフレームで最小化していた場合も、今回のメッセージ処理中に最小化を受けた場合も、
            // 復元時に時計を合わせ直してから寸法を 1 回だけ渡す。
            if (mainWindow && !m_bFramePacingMinimized && !bMinimizeSeen)
            {
                int clientWidth = 0;
                int clientHeight = 0;
                if (mainWindow->GetClientSize(clientWidth, clientHeight))
                {
                    sourceEngine->GetRenderWorld().Resize(static_cast<uint32_t>(clientWidth), static_cast<uint32_t>(clientHeight));
                    bClientSizeSent = true;
                }
            }
            exitRequested=platformApp->IsExitRequested();
            if(exitRequested) exitCode=platformApp->GetExitCode();
        }
        // WM_CLOSE はメッセージを回す間に届くので、このフレームの全ての閉じる要求に同じ時刻を使う。
        const int64_t closeRequestedAt = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const auto sourceSerial = m_InputFocusConnectionSerial;
#if NORVES_BUILD_DEVELOPMENT
        if (!sourceEngine) return false;
        const uint64_t frame = sourceEngine->GetFrameCount();
        if (!exitRequested)
        {
            if (ConsumeSimulatedWindowEvent(frame, m_SimulateFocusLossFrame, "focus_lost", &m_SimulateFocusGainFrame))
            {
                m_bSimulatedFocusLoss = true;
                if (m_InputWindow) m_InputWindow->SetInputSuppressed(m_bSimulatedFocusLoss);
                // 実際のフォーカス喪失中は、獲得通知を挟むと音声の一時停止が解除される。
                OnWindowInputFocusChanged(m_bRealInputFocused && !m_bSimulatedFocusLoss);
            }
            if (ConsumeSimulatedWindowEvent(frame, m_SimulateFocusGainFrame, "focus_gained"))
            {
                m_bSimulatedFocusLoss = false;
                if (m_InputWindow) m_InputWindow->SetInputSuppressed(m_bSimulatedFocusLoss);
                OnWindowInputFocusChanged(m_bRealInputFocused && !m_bSimulatedFocusLoss);
            }
            if (ConsumeSimulatedWindowEvent(frame, m_SimulateMinimizeFrame, "minimized", &m_SimulateRestoreFrame))
            {
                m_bSimulatedMinimize = true;
                OnWindowMinimizedChanged(m_bRealMinimized || m_bSimulatedMinimize);
            }
            if (ConsumeSimulatedWindowEvent(frame, m_SimulateRestoreFrame, "restored"))
            {
                m_bSimulatedMinimize = false;
                OnWindowMinimizedChanged(m_bRealMinimized || m_bSimulatedMinimize);
            }
        }
#endif
        // フォーカス通知中に生じた次の入力変更も、ハンドラに渡す前に適用する。
        (void)ApplyPendingInputDeviceFocus();
        // Handlerはここでwindow/platformを破棄し得るので、以後借用platformへ触れない。
        DispatchInputFocusEvents();
        if(!GEngine || GEngine!=sourceEngine) return false;
        if(exitRequested)
        {
            GEngine->RequestExit(exitCode);return false;
        }
        // 模擬の通知も含め、キューを空にする前に最小化の有無を確かめる。
        bMinimizeSeen = bMinimizeSeen || hasPendingMinimize();
        DispatchMinimizedEvents();
        if (GEngine != sourceEngine) return false;

        const bool bMinimized = IsInputWindowConnected() && m_bLastMinimized;
        if ((m_bFramePacingMinimized || bMinimizeSeen) && !bMinimized)
        {
            ResetFrameClock();
            if (auto* mainWindow = sourceEngine->GetMainWindow(); !bClientSizeSent && mainWindow)
            {
                int clientWidth = 0;
                int clientHeight = 0;
                if (mainWindow->GetClientSize(clientWidth, clientHeight))
                {
                    sourceEngine->GetRenderWorld().Resize(static_cast<uint32_t>(clientWidth), static_cast<uint32_t>(clientHeight));
                }
            }
            LOG_INFO("FRAME_CLOCK_RESET reason=restore 最小化から戻ったのでフレームの時計を合わせ直しました");
            // 復元先が別のモニターでも移動通知がないことがある。
            m_bDisplayHdrRefreshPending = true;
        }
        m_bFramePacingMinimized = bMinimized;
        // 候補の照会後に要求した形式が使えなくなった場合も、窓の通知を待たずに判定し直す。
        if (!bMinimized && (m_bDisplayHdrRefreshPending || sourceEngine->m_bHdrSurfaceRetryPending ||
                            sourceEngine->GetRenderWorld().IsRequestedSurfacePending()))
        {
            // 窓の通知が重なったときは、候補の再試行と一緒に OS の状態も取り直す。
            const bool bRetryOnly = !m_bDisplayHdrRefreshPending;
            m_bDisplayHdrRefreshPending = false;
            sourceEngine->RefreshDisplayHdrInternal(bRetryOnly);
        }

        uint32_t forced = 0;
        uint32_t allowed = 0;
        uint32_t deferred = 0;
        uint32_t ignored = 0;
        [[maybe_unused]] bool simulated = false;
        const auto countOutcome = [&](ECloseRequestOutcome outcome) {
            switch (outcome)
            {
            case ECloseRequestOutcome::Forced:   ++forced; break;
            case ECloseRequestOutcome::Allowed:  ++allowed; break;
            case ECloseRequestOutcome::Deferred: ++deferred; break;
            case ECloseRequestOutcome::Ignored:  ++ignored; break;
            }
        };

        for (uint32_t i = 0; i < closeRequestCount; ++i)
        {
            if (GEngine != sourceEngine) return false;
            if (sourceEngine->IsExitRequested() || sourceSerial != m_InputFocusConnectionSerial) break;
            countOutcome(HandleCloseRequest(sourceEngine, closeRequestedAt));
        }
        if (GEngine != sourceEngine) return false;
#if NORVES_BUILD_DEVELOPMENT
        if (!sourceEngine->IsExitRequested() && sourceSerial == m_InputFocusConnectionSerial &&
            ConsumeSimulatedWindowEvent(frame, m_SimulateCloseRequestFrame, "close_request", nullptr, false))
        {
            simulated = true;
            countOutcome(HandleCloseRequest(sourceEngine, closeRequestedAt));
            if (GEngine != sourceEngine) return false;
        }
#endif
        if (forced || allowed || deferred || ignored)
        {
            LOG_INFO("WINDOW_CLOSE_REQUEST forced=%u allowed=%u deferred=%u ignored=%u simulated=%u このフレームの閉じる要求を配り終えました",
                forced, allowed, deferred, ignored, static_cast<unsigned>(simulated));
        }
        return !GEngine->IsExitRequested();
    }

    void ApplicationProcessor::TickSimulationAndHaptics(int64_t rawDeltaNanoseconds, float deltaTime,
        Application::IApplicationHandler* handler)
    {
        if (!GEngine)
        {
            return;
        }
        (void)ApplyPendingInputDeviceFocus();
        const bool bBridgeAdvance = handler ? handler->ShouldAdvanceSimulation() : true;
        const bool bWorldAdvance = ShouldAdvanceWorld(bBridgeAdvance);
        // シミュレーションが振動の再生を要求する前に、ワールドの停止状態を振動出力に反映する。
        (void)GEngine->SetHapticsPaused(!bWorldAdvance);
        const FixedStepAdvanceResult result = TickSimulation(rawDeltaNanoseconds, deltaTime, bBridgeAdvance, handler);
        ReportFixedStepDrops(result, rawDeltaNanoseconds);
        const bool hapticsHealthy = UpdateHapticsFrame(rawDeltaNanoseconds);
        if (!hapticsHealthy && !m_HapticsFailureWarned)
        {
            LOG_WARNING("振動出力が未回復のerrorを報告しています");
        }
        m_HapticsFailureWarned = !hapticsHealthy;
    }

    void ApplicationProcessor::ReportFixedStepDrops(const FixedStepAdvanceResult& result, int64_t rawDeltaNanoseconds)
    {
#if NORVES_ENABLE_LOGGING || NORVES_ENABLE_STATS
        Detail::FixedStepDropReportState state{
            m_FixedStepDroppedTotal, m_FixedStepDropNanosecondsSinceLog, m_bFixedStepDropLogged};
        const auto report = Detail::ObserveFixedStepAdvance(state, result, rawDeltaNanoseconds);
        m_FixedStepDroppedTotal = state.TotalDroppedSteps;
        m_FixedStepDropNanosecondsSinceLog = state.NanosecondsSinceLog;
        m_bFixedStepDropLogged = state.bLogged;

#if NORVES_ENABLE_LOGGING
        if (report.bLog)
        {
            LOG_WARNING("FIXED_STEP_DROPPED dropped=%llu total=%llu frame=%llu",
                        static_cast<unsigned long long>(report.DroppedSteps),
                        static_cast<unsigned long long>(report.TotalDroppedSteps),
                        static_cast<unsigned long long>(GEngine->GetFrameCount()));
        }
#endif
#if NORVES_ENABLE_STATS
        NorvesLib::Debug::StatsManager::Get().SetFixedStepDroppedStepsTotal(report.TotalDroppedSteps);
#endif
#else
        (void)result;
        (void)rawDeltaNanoseconds;
#endif
    }

    bool ApplicationProcessor::UpdateHapticsFrame(int64_t rawDeltaNanoseconds)
    {
        if (!GEngine || rawDeltaNanoseconds < 0)
        {
            return false;
        }
        const bool healthy = GEngine->UpdateHaptics(static_cast<double>(rawDeltaNanoseconds) * 1e-9);
        (void)ApplyPendingInputDeviceFocus();
        return healthy;
    }

    FixedStepAdvanceResult ApplicationProcessor::TickSimulation(
        int64_t rawDeltaNanoseconds, float deltaTime, bool bBridgeAdvance,
        Application::IApplicationHandler* handler)
    {
        // GameMode がこのフレーム中にポーズを切り替えた場合は、次のフレームから反映する。
        const bool bWorldAdvance = ShouldAdvanceWorld(bBridgeAdvance);
#if NORVES_BUILD_DEVELOPMENT
        // デバッグのポーズ中に歩数が残っていれば、このフレームは固定ステップ 1 つ分だけ進める（1 Tick = 1 固定ステップ）
        const bool bDebugStep = m_bSimulationStepPaused && bWorldAdvance;
        const uint32_t fixedRate = m_FixedStepScheduler->GetRate();
        const int64_t frameNanoseconds = (bDebugStep && fixedRate > 0)
            ? static_cast<int64_t>(1'000'000'000ull / fixedRate)
            : rawDeltaNanoseconds;
        const float frameSeconds = bDebugStep ? m_FixedStepScheduler->GetDeltaSeconds() : deltaTime;
#else
        const int64_t frameNanoseconds = rawDeltaNanoseconds;
        const float frameSeconds = deltaTime;
#endif
        auto& timeSystem = GEngine->GetTimeSystem();
        if (timeSystem.BeginFrame(frameNanoseconds, frameSeconds, bWorldAdvance) != TimeSystemResult::Success)
        {
            LOG_ERROR("時間倍率の計算に失敗したためシミュレーションを停止します");
            GEngine->RequestExit(1);
            return {EFixedStepAdvanceStatus::InvalidDelta, 0, 0, m_FixedStepScheduler->GetRemainderScaledUnits()};
        }
        const auto times = timeSystem.GetFrameTimes();
        // 拡張パスのゲームの時間は、気象と同じ World チャンネルの時間を World が進むフレームだけ積む。
        // ポーズ中はゲームの時間も止まる。
        GEngine->GetRenderWorld().GetRenderingCoordinator().AdvanceGameTime(times.World, bWorldAdvance);
        auto& timing = GEngine->m_FixedStepFrameTiming;
        if (timing.Serial == std::numeric_limits<uint64_t>::max())
        {
            GEngine->RequestExit(1);
            return {EFixedStepAdvanceStatus::InvalidDelta, 0, 0, m_FixedStepScheduler->GetRemainderScaledUnits()};
        }
        const uint64_t serial = timing.Serial + 1;
        timing = {};
        timing.Serial = serial;
        timing.Rate = m_FixedStepScheduler->GetRate();
        timing.InputNanoseconds = times.PhysicsDeltaNanoseconds;
        timing.StartRemainderScaledUnits = m_FixedStepScheduler->GetRemainderScaledUnits();
#if NORVES_BUILD_DEVELOPMENT
        // デバッグのポーズ中は、コマ送りを受けたフレームだけ GameMode も固定ステップ 1 つ分の秒で進める
        // （シーンの物体を止める。ポーズの解除とフリーカメラは handler の OnUpdate で毎フレーム読む）
        const bool bDebugHold = m_bSimulationStepPaused && !bDebugStep;
        if (bBridgeAdvance && !bDebugHold)
#else
        if (bBridgeAdvance)
#endif
        {
            // Bridge が進む間は、ゲーム内ポーズ中も GameMode の状態機械を進める。
            Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "GameMode");
            RunFrameStage(EFrameStage::PreSimulation, times.Unscaled, handler);
        }
        if (bWorldAdvance)
        {
            Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "World");
            GEngine->GetWorld().Tick(times);
            GEngine->GetVegetation().Tick(times.World);
            RunFrameStage(EFrameStage::PostTick, times.Particle, handler);
        }
        else if (bBridgeAdvance)
        {
            // ポーズ中は印の付いたものを上限で丸める前の実経過秒で進め、読み込みも継続する。通常時の読み込みは PostTick で行う。
            const float elapsedSeconds = rawDeltaNanoseconds > 0
                ? static_cast<float>(static_cast<double>(rawDeltaNanoseconds) * 1e-9)
                : 0.0f;
            Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "World");
            GEngine->GetWorld().TickWhenPaused(elapsedSeconds);
            GEngine->GetStreamingSystem().Update();
            GEngine->GetScatterSystem().PublishSkyOccluders();
        }
        Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "Fixed");
#if NORVES_BUILD_DEVELOPMENT
        const FixedStepAdvanceResult result = bDebugStep
            ? AdvanceDebugFixedStep(&timing)
            : AdvanceFixedSimulation(times.PhysicsDeltaNanoseconds, bWorldAdvance, &timing);
        if (bDebugStep && m_PendingSimulationSteps > 0)
        {
            --m_PendingSimulationSteps;
        }
        // デバッグのポーズ中は最後に進めた固定ステップの状態をそのまま見せる（前後の歩の間へ補間しない）
        const float interpolationAlpha = m_bSimulationStepPaused
            ? 1.0f
            : static_cast<float>(result.RemainderScaledUnits) / 1'000'000'000.0f;
#else
        const FixedStepAdvanceResult result =
            AdvanceFixedSimulation(times.PhysicsDeltaNanoseconds, bWorldAdvance, &timing);
        const float interpolationAlpha = static_cast<float>(result.RemainderScaledUnits) / 1'000'000'000.0f;
#endif
        Diagnostics::SetCrashThreadStage(Diagnostics::CrashThreadRole::Game, "LateUpdate");
        (void)GEngine->GetWorld().SetRenderInterpolationAlpha(interpolationAlpha);
        if (bWorldAdvance)
        {
            // ワールドが進むフレームだけ LateTick と後続の PostLateTick を実行する。
            GEngine->GetWorld().LateTick(times);
        }
        GEngine->UpdateWorldFieldInteractors();
        // 気象の解決値はポーズの間も毎フレーム書く（値は変わらない）。無効なら何も書かない。
        // 近距離の雨のインスタンスも同じ所で作る・更新する・破棄する。
        GEngine->GetEnvironment().PublishTo(GEngine->GetRenderWorld());
        GEngine->GetEnvironment().UpdateRainNear(GEngine->GetParticleSystem().GetVfxEffects());
        if (bWorldAdvance)
        {
            RunFrameStage(EFrameStage::PostLateTick, times.Unscaled, handler);
        }
        return result;
    }

    bool ApplicationProcessor::BeginInputFrame(int64_t timeNanoseconds)
    {
        if (!GEngine || timeNanoseconds < 0) return false;
        const double time = static_cast<double>(timeNanoseconds) / 1'000'000'000.0;
        if (!GEngine->GetInputSystem().CanBeginFrame(time))
        {
            return false;
        }
        if (!GEngine->GetInputMapper().BeginFrame(time)) return false;
        // Mapperの時刻検証成功後、message配送前に正本の前frame保存/累積解除も行う。
        if (!GEngine->GetInputSystem().BeginFrame(time))
        {
            return false;
        }
        GEngine->GetInputRebindCapture().BeginFrame();
        return true;
    }
    bool ApplicationProcessor::UpdateInputFrame(int64_t timeNanoseconds, int64_t rawDeltaNanoseconds)
    {
        if (!GEngine || timeNanoseconds < 0) return false;
        const double time = static_cast<double>(timeNanoseconds) / 1'000'000'000.0;
        const double dt = rawDeltaNanoseconds > 0
            ? static_cast<double>(rawDeltaNanoseconds) / 1'000'000'000.0 : 0.0;
        GEngine->GetInputDebugOverlay().Advance();
        GEngine->GetInputRebindCapture().Advance();
        return GEngine->GetInputMapper().Update(time, dt);
    }

    int64_t ApplicationProcessor::AcquireFrameDeltaNanoseconds()
    {
        const int64_t measuredDeltaNanoseconds = CalculateRawDeltaTimeNanoseconds();
        return m_FrameClock->Next(measuredDeltaNanoseconds, m_FixedFrameClock);
    }

    int64_t ApplicationProcessor::CalculateRawDeltaTimeNanoseconds()
    {
        const int64_t currentTimeNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const int64_t rawDeltaNanoseconds = currentTimeNanoseconds - m_LastFrameTimeNanoseconds;
        m_LastFrameTimeNanoseconds = currentTimeNanoseconds;
        return rawDeltaNanoseconds;
    }

    float ApplicationProcessor::ClampVariableDeltaTime(int64_t rawDeltaNanoseconds) const
    {
        if (rawDeltaNanoseconds <= 0)
        {
            return 0.0f;
        }

        constexpr int64_t MaximumVariableDeltaNanoseconds = 100'000'000;
        const int64_t clampedNanoseconds = rawDeltaNanoseconds < MaximumVariableDeltaNanoseconds
            ? rawDeltaNanoseconds
            : MaximumVariableDeltaNanoseconds;
        return static_cast<float>(clampedNanoseconds) / 1'000'000'000.0f;
    }

    FixedStepAdvanceResult ApplicationProcessor::AdvanceFixedSimulation(
        int64_t rawDeltaNanoseconds,
        bool bAdvanceSimulation, FixedStepFrameTiming* timing)
    {
        FixedStepAdvanceResult result = m_FixedStepScheduler->Advance(
            rawDeltaNanoseconds,
            bAdvanceSimulation);
        if (timing)
        {
            timing->Advance = result;
            timing->bScheduled = true;
        }
        if (result.Status != EFixedStepAdvanceStatus::Advanced || result.ExecutedSteps == 0)
        {
            return result;
        }

        RunFixedSteps(result.ExecutedSteps);
        return result;
    }

#if NORVES_BUILD_DEVELOPMENT
    FixedStepAdvanceResult ApplicationProcessor::AdvanceDebugFixedStep(FixedStepFrameTiming* timing)
    {
        // 止めた扱いで呼び、走っているか・持ち主のスレッドかだけを確かめる（この呼び出しは余りを変えない）
        FixedStepAdvanceResult result = m_FixedStepScheduler->Advance(0, false);
        if (result.Status == EFixedStepAdvanceStatus::Paused)
        {
            result = {EFixedStepAdvanceStatus::Advanced, 1, 0, m_FixedStepScheduler->GetRemainderScaledUnits()};
        }
        if (timing)
        {
            timing->Advance = result;
            timing->bScheduled = true;
        }
        if (result.Status == EFixedStepAdvanceStatus::Advanced)
        {
            RunFixedSteps(1);
        }
        return result;
    }
#endif

    void ApplicationProcessor::RunFixedSteps(uint64_t steps)
    {
        if (steps == 0)
        {
            return;
        }

        const float FixedDeltaTime = m_FixedStepScheduler->GetDeltaSeconds();
        World& world = GEngine->GetWorld();
        // 同じフレームの複数の固定ステップは、更新への参加の番号を共有する
        Ecs::EcsCollectionScope collection(world.GetScheduler());
        // 固定ステップの段のシステム（物理モジュールが登録する前の写し・一歩など）へ 1 歩の時間を渡す。
        // 段を直接走らせる呼び出し（テスト）へ残さないよう、抜けるときに外す
        struct FixedStageDelta
        {
            Ecs::SystemScheduler& Scheduler;
            Ecs::EcsStageId Stages[3];
            FixedStageDelta(Ecs::SystemScheduler& scheduler, float delta)
                : Scheduler(scheduler)
                , Stages{scheduler.FindStage("FixedBegin"), scheduler.FindStage("FixedTick"), scheduler.FindStage("FixedEnd")}
            {
                for (const Ecs::EcsStageId stage : Stages)
                {
                    (void)Scheduler.SetStageDefaultDelta(stage, delta);
                }
            }
            ~FixedStageDelta()
            {
                for (const Ecs::EcsStageId stage : Stages)
                {
                    (void)Scheduler.SetStageDefaultDelta(stage, 0.0f);
                }
            }
        } fixedStageDelta(world.GetScheduler(), FixedDeltaTime);
        // 1 歩: World の段 FixedBegin → 段 FixedModulePre: モジュールの PreFixedTick → World の段 FixedTick →
        // 段 FixedModulePost: モジュールの FixedTick → World の段 FixedEnd
        for (uint64_t step = 0; step < steps; ++step)
        {
            world.BeginFixedStep();
            RunFrameStage(EFrameStage::FixedModulePre, FixedDeltaTime, nullptr);
            world.DispatchFixedTick(FixedDeltaTime);
            RunFrameStage(EFrameStage::FixedModulePost, FixedDeltaTime, nullptr);
            world.EndFixedStep();
        }
    }

    void ApplicationProcessor::EnsureFrameStages()
    {
        if (m_FrameStageScheduler)
        {
            return;
        }
        m_FrameStageWorld = Container::MakeUnique<Ecs::EcsWorld>();
        m_FrameStageScheduler = Container::MakeUnique<Ecs::SystemScheduler>(*m_FrameStageWorld);
        Ecs::SystemScheduler& scheduler = *m_FrameStageScheduler;

        // 段は 1 フレームの中で走る順に足す（World の段 Tick・Fixed*・LateTick・Sync はその間に World が走らせる）
        static constexpr const char* kStageNames[static_cast<size_t>(EFrameStage::Count)] = {
            "PreUpdate", "PreSimulation", "PostTick", "FixedModulePre", "FixedModulePost", "PostLateTick", "PostUpdate"};
        for (size_t index = 0; index < static_cast<size_t>(EFrameStage::Count); ++index)
        {
            m_FrameStages[index] = scheduler.AddStage(kStageNames[index]);
        }

        // 段の GameThreadOnly のシステムは登録順に単独の波で走る。中身はそれぞれの持ち主の関数を呼ぶだけ
        auto add = [&](EFrameStage stage, const char* name, Ecs::EcsSystemFn fn)
        {
            Ecs::SystemDesc desc;
            desc.Name = name;
            desc.Stage = m_FrameStages[static_cast<size_t>(stage)];
            desc.Thread = ThreadPolicy::GameThreadOnly;
            desc.Run = fn;
            desc.User = this;
            if (scheduler.RegisterSystem(desc) == Ecs::kInvalidEcsSystem)
            {
                LOG_ERROR("ApplicationProcessor: フレームの段のシステム %s を登録できなかった", name);
            }
        };
        using Context = Ecs::EcsSystemContext;

        add(EFrameStage::PreUpdate, "PreUpdate.HandlerUpdate",
            [](void* user, const Context& context)
            {
                auto* self = static_cast<ApplicationProcessor*>(user);
                const auto skeletalTick = TickSkeletalOwnerAssetsAndHandler(
                    NorvesLib::Core::GEngine.GetSkeletalAssetSession(), self->m_FrameStageHandler, context.DeltaTime);
                if (skeletalTick.Status != SkeletalRuntimeStatus::Success)
                {
                    self->m_bFrameStageAbort = true;
                    GEngine->RequestExit(skeletalTick.Status == SkeletalRuntimeStatus::Closed ? 0 : 1);
                }
            });
        add(EFrameStage::PreUpdate, "PreUpdate.ScriptBegin",
            [](void* user, const Context& context)
            {
                if (static_cast<ApplicationProcessor*>(user)->m_bFrameStageAbort)
                {
                    return;
                }
                if (NorvesLib::Core::GEngine.GetScriptRuntime().BeginFrameMaintenance(context.DeltaTime) !=
                    EScriptRuntimeResult::Success)
                {
                    LOG_ERROR("ScriptRuntime BeginFrameMaintenance failed");
                }
            });

        add(EFrameStage::PreSimulation, "PreSimulation.GameModeStateMachine",
            [](void*, const Context& context) { GEngine->UpdateGameModeStateMachine(context.DeltaTime); });

        add(EFrameStage::PostTick, "PostTick.Particles",
            [](void*, const Context& context) { GEngine->GetParticleSystem().Tick(context.DeltaTime, GEngine->GetTimeSystem().GetFrameTimes().Unscaled); });
        // 気象は World のチャンネルの dt で進める（この段の dt は粒子の dt なので使わない）
        add(EFrameStage::PostTick, "PostTick.Environment",
            [](void*, const Context&) { GEngine->GetEnvironment().Tick(GEngine->GetTimeSystem().GetFrameTimes().World); });
        add(EFrameStage::PostTick, "PostTick.Streaming",
            [](void*, const Context&)
            {
                GEngine->GetStreamingSystem().Update();
                // 同じフレームの PostPhysics で毛の雨よけを判定する前に、休眠と常駐の変更を公開する。
                GEngine->GetScatterSystem().PublishSkyOccluders();
            });

        add(EFrameStage::FixedModulePre, "FixedModulePre.PreFixedTick",
            [](void*, const Context& context) { Module::GetModuleRegistry().DispatchPreFixedTick(context.DeltaTime); });
        add(EFrameStage::FixedModulePost, "FixedModulePost.FixedTick",
            [](void*, const Context& context) { Module::GetModuleRegistry().DispatchFixedTick(context.DeltaTime); });

        add(EFrameStage::PostLateTick, "PostLateTick.ModuleLateTick",
            [](void*, const Context& context) { Module::GetModuleRegistry().DispatchLateTick(context.DeltaTime); });
        add(EFrameStage::PostLateTick, "PostLateTick.HandlerLateUpdate",
            [](void* user, const Context& context)
            {
                if (Application::IApplicationHandler* handler = static_cast<ApplicationProcessor*>(user)->m_FrameStageHandler)
                {
                    handler->OnLateUpdate(context.DeltaTime);
                }
            });

        add(EFrameStage::PostUpdate, "PostUpdate.ScriptEnd",
            [](void*, const Context&)
            {
                if (NorvesLib::Core::GEngine.GetScriptRuntime().EndFrameMaintenance() != EScriptRuntimeResult::Success)
                {
                    LOG_ERROR("ScriptRuntime EndFrameMaintenance failed");
                }
            });
        // 空の registry では何もしない
        add(EFrameStage::PostUpdate, "PostUpdate.ModuleTick",
            [](void*, const Context& context) { Module::GetModuleRegistry().TickAll(context.DeltaTime); });
    }

    void ApplicationProcessor::RunFrameStage(EFrameStage stage, float deltaTime, Application::IApplicationHandler* handler)
    {
        EnsureFrameStages();
        if (stage == EFrameStage::PreUpdate)
        {
            m_bFrameStageAbort = false;
        }
        // 段の中の handler は呼び手の借用。例外で抜けても前の値へ戻す
        struct HandlerScope
        {
            Application::IApplicationHandler*& Slot;
            Application::IApplicationHandler* Previous;
            HandlerScope(Application::IApplicationHandler*& slot, Application::IApplicationHandler* handler)
                : Slot(slot), Previous(slot)
            {
                Slot = handler;
            }
            ~HandlerScope()
            {
                Slot = Previous;
            }
        } handlerScope(m_FrameStageHandler, handler);
        // システムは channel 0 の delta を受け取る
        const float deltas[1] = {deltaTime};
        const uint32_t stageId = m_FrameStages[static_cast<size_t>(stage)];
        if (!m_FrameStageScheduler->RunStage(stageId, Container::Span<const float>(deltas, 1)))
        {
            LOG_ERROR("ApplicationProcessor: フレームの段 %u を走らせられなかった", stageId);
        }
    }

    bool ApplicationProcessor::CreateEngine()
    {
        if (GEngine)
        {
            LOG_WARNING("Engine already exists");
            return true;
        }

        GEngine = new Engine();
        LOG_INFO("Engine created successfully");
        return true;
    }

    void ApplicationProcessor::DestroyEngine()
    {
        if (GEngine)
        {
            delete GEngine;
            GEngine = nullptr;
            LOG_INFO("Engine destroyed");
        }
    }

    bool ApplicationProcessor::CreatePlatformApplication(const Boot::BootConfig &config)
    {
        auto platformApp = Platform::CreatePlatformApplication();
        if (!platformApp)
        {
            LOG_ERROR("Failed to create platform application");
            return false;
        }

        if (!platformApp->Initialize(config.Arguments))
        {
            LOG_ERROR("Failed to initialize platform application");
            return false;
        }

        GEngine->SetPlatformApp(std::move(platformApp));
        LOG_INFO("Platform application created and initialized");
        return true;
    }

    bool ApplicationProcessor::CreateMainWindow(const Boot::BootConfig &config)
    {
        return CreateConfiguredMainWindow(config, GetBootDisplaySettings(config), config.bWindowBackground, true);
    }

    static bool CreateConfiguredMainWindow(const Boot::BootConfig& config, const DisplaySettings& display,
                                           bool bWindowBackground, bool bFitToWorkArea)
    {
        auto window = Platform::CreatePlatformWindow();
        if (!window)
        {
            LOG_ERROR("ウィンドウを作成できなかった");
            return false;
        }

        WindowCreateDesc desc;
        desc.ClientWidth = display.ClientWidth;
        desc.ClientHeight = display.ClientHeight;
        desc.Mode = display.Mode;
        desc.bResizable = config.bResizable;
        desc.bFitToWorkArea = bFitToWorkArea;
        std::memcpy(desc.MonitorDeviceName, display.MonitorDeviceName, sizeof(desc.MonitorDeviceName) - 1);
        if (!window->Create(config.WindowTitle, desc))
        {
            LOG_ERROR("指定した表示設定でウィンドウを作成できなかった");
            return false;
        }

        if (bWindowBackground)
        {
            window->ShowInBackground();
        }
        else
        {
            window->Show();
        }

        // プラットフォームアプリケーションにウィンドウを登録
        auto *platformApp = GEngine->GetPlatformApp();
        if (platformApp)
        {
            platformApp->RegisterWindow(window);
        }

        GEngine->SetMainWindow(window);
        LOG_INFO("主窓を作成した");
        return true;
    }

} // namespace NorvesLib::Core::Engine

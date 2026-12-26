// 開発ビルドで指定したスレッドに異常を起こし、発火直前の目印をログに残す。
#if NORVES_BUILD_DEVELOPMENT

#include "Diagnostics/DebugCrash.h"

#include "Container/StringView.h"
#include "Diagnostics/CrashBreadcrumbs.h"
#include "Engine/ApplicationExitFramePolicy.h"
#include "Logging/LogMacros.h"
#include "Rendering/IViewPass.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/ICommandList.h"
#include "RHI/IDevice.h"
#include "Thread/Atomic.h"
#include "Thread/JobSystem.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        struct KindName
        {
            DebugCrashKind Kind;
            const char* Name;
        };

        constexpr KindName KindNames[] = {
            {DebugCrashKind::AvGame, "av-game"},
            {DebugCrashKind::AvRender, "av-render"},
            {DebugCrashKind::AvWorker, "av-worker"},
            {DebugCrashKind::ThrowWorker, "throw-worker"},
            {DebugCrashKind::Abort, "abort"},
            {DebugCrashKind::StackOverflow, "stack-overflow"},
            {DebugCrashKind::FatalRender, "fatal-render"},
            {DebugCrashKind::StartupFail, "startup-fail"},
            {DebugCrashKind::GpuFault, "gpu-fault"},
        };

        DebugCrashKind g_kind = DebugCrashKind::None;
        bool g_bTriggered = false;
        Thread::Atomic<uint64_t> g_frame{1};
        Thread::Atomic<DebugCrashKind> g_pendingRenderKind{DebugCrashKind::None};

        // ゲーム側は許可後の各パケットにパス名を写し、描画側だけが最初の一致を記録する。
        char g_passName[CrashPassNameBytes]{};
        bool g_bGpuFaultConsumed = false;

        DebugCrashKind ParseKind(Container::StringView value, uint64_t& frame)
        {
            auto suffix = value.find('@');
            const auto name = value.substr(0, suffix);
            DebugCrashKind kind = DebugCrashKind::None;
            for (const auto& entry : KindNames)
            {
                if (name.compare(entry.Name) == 0)
                {
                    kind = entry.Kind;
                    break;
                }
            }

            constexpr Container::StringView framePrefix = TEXT("frame=");
            constexpr Container::StringView passPrefix = TEXT("pass=");
            bool bHasFrame = false;
            Container::StringView pass;
            while (suffix != Container::StringView::npos)
            {
                value = value.substr(suffix + 1);
                suffix = value.find('@');
                const auto option = value.substr(0, suffix);
                if (!bHasFrame && option.find(framePrefix) == 0)
                {
                    // @pass が続く場合も数値の末尾で文字列を終端する。
                    const Container::String number(option.substr(framePrefix.size()));
                    frame = Engine::Detail::ParsePositiveExitFrameValue(number.c_str(), bHasFrame);
                    if (!bHasFrame)
                    {
                        return DebugCrashKind::None;
                    }
                }
                else if (kind == DebugCrashKind::GpuFault && pass.empty() && option.find(passPrefix) == 0)
                {
                    pass = option.substr(passPrefix.size());
                    if (pass.empty() || pass.size() >= sizeof(g_passName))
                    {
                        return DebugCrashKind::None;
                    }
                }
                else
                {
                    return DebugCrashKind::None;
                }
            }

            if (kind == DebugCrashKind::GpuFault)
            {
                if (pass.empty())
                {
                    return DebugCrashKind::None;
                }
                std::memcpy(g_passName, pass.data(), pass.size());
                g_passName[pass.size()] = '\0';
            }
            return kind;
        }

        void LogFire(DebugCrashKind kind, uint64_t frame, const char* passName = nullptr)
        {
            NORVES_LOG_ERROR("DebugCrash", "DEBUG_CRASH_FIRE kind=%s frame=%llu%s%s",
                             ToString(kind), static_cast<unsigned long long>(frame),
                             passName ? " pass=" : "", passName ? passName : "");
#if NORVES_ENABLE_LOGGING
            Logging::Logger::GetInstance().Flush();
#endif
        }

        void LogGpuFaultFailure(const char* reason) noexcept
        try
        {
            NORVES_LOG_WARNING("DebugCrash", "DEBUG_CRASH_GPU_FAULT_FAILED reason=%s", reason);
        }
        catch (...)
        {
            // 警告を書けない場合も描画は続ける。
        }

        // 実行時にアドレスを読み取り、最適化後も書き込み命令を残す。
        volatile uintptr_t g_faultAddress = 0;

        void CauseAccessViolation()
        {
            *reinterpret_cast<volatile int*>(g_faultAddress) = 1;
        }

        volatile uint32_t g_stackResult = 0;

        __declspec(noinline) uint32_t ConsumeStack(uint32_t depth)
        {
            // 深さで添字を変えて配列を確保し、再帰から戻った後にも読み出して末尾呼び出しを防ぐ。
            volatile uint8_t page[4096];
            const auto index = depth % sizeof(page);
            page[index] = static_cast<uint8_t>(depth);
            if (g_stackResult != 0)
            {
                return page[index];
            }
            const uint32_t result = ConsumeStack(depth + 1);
            return result + page[index];
        }

        void SubmitWorkerCrash(DebugCrashKind kind, uint64_t frame)
        {
            bool bAccepted = false;
            try
            {
                bAccepted = Thread::JobSystem::Get().SubmitTask(Thread::Task::Create([kind, frame]()
                {
                    LogFire(kind, frame);
                    if (kind == DebugCrashKind::ThrowWorker)
                    {
                        throw std::runtime_error("debug-crash throw-worker");
                    }
                    CauseAccessViolation();
                }));
            }
            catch (...)
            {
                // 作成や投入で例外が起きた場合も、ゲームスレッドでは警告だけを出す。
            }
            if (!bAccepted)
            {
                NORVES_LOG_WARNING("DebugCrash", "DEBUG_CRASH_SUBMIT_FAILED kind=%s frame=%llu",
                                   ToString(kind), static_cast<unsigned long long>(frame));
            }
        }

        class DebugCrashOverlayPass final : public Rendering::IViewPass
        {
        public:
            const char* GetName() const override
            {
                return "DebugCrash";
            }

            bool Initialize(Rendering::ViewRenderContext&) override
            {
                m_bInitialized = true;
                return true;
            }

            void Setup(Rendering::ViewRenderContext&) override {}
            void Shutdown() override {}

            void Execute(Rendering::ViewRenderContext&) override
            {
                // 同じパスを複数のパケットが借りていても、最初に実行されたものだけが発火する。
                const auto kind = g_pendingRenderKind.Exchange(DebugCrashKind::None);
                if (kind == DebugCrashKind::None)
                {
                    return;
                }
                LogFire(kind, g_frame.Load());
                if (kind == DebugCrashKind::FatalRender)
                {
                    throw std::runtime_error("debug-crash fatal-render");
                }
                CauseAccessViolation();
            }
        };

        DebugCrashOverlayPass g_overlayPass;
    }

    const char* ToString(DebugCrashKind kind) noexcept
    {
        for (const auto& entry : KindNames)
        {
            if (entry.Kind == kind)
            {
                return entry.Name;
            }
        }
        return "none";
    }

    void ConfigureDebugCrash(const Container::VariableArray<Container::String>& arguments)
    {
        g_pendingRenderKind.Store(DebugCrashKind::None);
        g_kind = DebugCrashKind::None;
        g_bTriggered = false;
        g_bGpuFaultConsumed = false;
        g_frame.Store(1);

        constexpr Container::StringView prefix = TEXT("--debug-crash=");
        for (const auto& argument : arguments)
        {
            if (!Engine::Detail::MatchExitFramePrefix(argument.c_str(), prefix.data()))
            {
                continue;
            }

            uint64_t frame = 1;
            g_kind = ParseKind(argument.c_str() + prefix.size(), frame);
            if (g_kind == DebugCrashKind::None)
            {
                NORVES_LOG_WARNING("DebugCrash", "DEBUG_CRASH_INVALID arg=\"%s\"", argument.c_str());
                return;
            }
            g_frame.Store(frame);
            const bool bGpuFault = g_kind == DebugCrashKind::GpuFault;
            NORVES_LOG_INFO("DebugCrash", "DEBUG_CRASH_ARMED kind=%s frame=%llu%s%s",
                            ToString(g_kind), static_cast<unsigned long long>(frame),
                            bGpuFault ? " pass=" : "", bGpuFault ? g_passName : "");
            return;
        }
    }

    DebugCrashKind GetDebugCrashKind() noexcept
    {
        return g_kind;
    }

    bool ShouldFailStartupForDebugCrash() noexcept
    {
        if (g_kind != DebugCrashKind::StartupFail)
        {
            return false;
        }
        if (!g_bTriggered)
        {
            g_bTriggered = true;
            LogFire(g_kind, g_frame.Load());
        }
        return true;
    }

    void TickDebugCrash(uint64_t frameCount)
    {
        if (g_kind == DebugCrashKind::None || g_kind == DebugCrashKind::StartupFail || g_bTriggered)
        {
            return;
        }
        const uint64_t frame = g_frame.Load();
        if (frameCount < frame)
        {
            return;
        }

        g_bTriggered = true;
        switch (g_kind)
        {
        case DebugCrashKind::AvRender:
        case DebugCrashKind::FatalRender:
            g_pendingRenderKind.Store(g_kind);
            break;
        case DebugCrashKind::GpuFault:
            // ゲーム側の g_bTriggered を見て、以降のパケットに指示を写す。
            break;
        case DebugCrashKind::AvWorker:
        case DebugCrashKind::ThrowWorker:
            SubmitWorkerCrash(g_kind, frame);
            break;
        case DebugCrashKind::AvGame:
            LogFire(g_kind, frame);
            CauseAccessViolation();
            break;
        case DebugCrashKind::Abort:
            LogFire(g_kind, frame);
            std::abort();
        case DebugCrashKind::StackOverflow:
            LogFire(g_kind, frame);
            g_stackResult = ConsumeStack(0);
            break;
        default:
            break;
        }
    }

    Rendering::IViewPass* GetDebugCrashOverlayPass() noexcept
    {
        return g_pendingRenderKind.Load() != DebugCrashKind::None ? &g_overlayPass : nullptr;
    }

    DebugGpuFaultRequest GetDebugGpuFaultRequest() noexcept
    {
        if (g_kind != DebugCrashKind::GpuFault || !g_bTriggered)
        {
            return {};
        }
        DebugGpuFaultRequest request;
        request.Frame = g_frame.Load();
        std::memcpy(request.PassName, g_passName, sizeof(request.PassName));
        return request;
    }

    void RecordDebugGpuFault(Rendering::ViewRenderContext& context, RHI::ICommandList& commandList,
                             const char* passName, uint32_t graphOrdinal, uint32_t executionOrder) noexcept
    {
        const auto* request = context.DebugGpuFault;
        if (!request || !request->PassName[0] || g_bGpuFaultConsumed || !passName ||
            std::strcmp(passName, request->PassName) != 0)
        {
            return;
        }

        // 準備に失敗しても、後続のパスや次のフレームで再試行しない。
        g_bGpuFaultConsumed = true;
        if (!context.Capabilities || !context.Capabilities->bBufferDeviceAddress)
        {
            return LogGpuFaultFailure("buffer_device_address_unavailable");
        }

        const char* reason = "shader_unavailable";
        try
        {
            RHI::ComputePipelineDesc desc;
            if (context.ShaderMgr)
            {
                desc.computeShader = context.ShaderMgr->LoadShader("debug_gpu_fault.comp", RHI::ShaderStage::Compute);
            }
            if (!desc.computeShader)
            {
                return LogGpuFaultFailure(reason);
            }

            reason = "pipeline_unavailable";
            const auto pipeline = context.Device ? context.Device->CreateComputePipeline(desc) : nullptr;
            if (!pipeline)
            {
                return LogGpuFaultFailure(reason);
            }

            reason = "record_failed";
            // UTF-8 の文字を途中で切らないよう、履歴に収まる長さへの切り詰めは RecordCrashPass に任せる。
            char markerName[sizeof("DebugGpuFault@") - 1 + CrashPassNameBytes];
            std::snprintf(markerName, sizeof(markerName), "DebugGpuFault@%s", request->PassName);
            commandList.SetCheckpoint(RecordCrashPass(context.FrameNumber, graphOrdinal, executionOrder, markerName));
            LogFire(DebugCrashKind::GpuFault, request->Frame, request->PassName);
            commandList.SetPipeline(pipeline);
            commandList.Dispatch(1, 1, 1);
        }
        catch (...)
        {
            LogGpuFaultFailure(reason);
        }
    }
} // namespace NorvesLib::Core::Diagnostics

#endif

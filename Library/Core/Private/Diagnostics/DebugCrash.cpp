// 開発ビルドで指定したスレッドに異常を起こし、発火直前の目印をログに残す。
#if NORVES_BUILD_DEVELOPMENT

#include "Diagnostics/DebugCrash.h"

#include "Container/StringView.h"
#include "Engine/ApplicationExitFramePolicy.h"
#include "Logging/LogMacros.h"
#include "Rendering/IViewPass.h"
#include "Thread/Atomic.h"
#include "Thread/JobSystem.h"

#include <cstdlib>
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
        };

        DebugCrashKind g_kind = DebugCrashKind::None;
        bool g_bTriggered = false;
        Thread::Atomic<uint64_t> g_frame{1};
        Thread::Atomic<DebugCrashKind> g_pendingRenderKind{DebugCrashKind::None};

        DebugCrashKind ParseKind(Container::StringView value, uint64_t& frame)
        {
            constexpr Container::StringView framePrefix = TEXT("@frame=");
            const auto suffix = value.find(framePrefix);
            frame = 1;
            if (suffix != Container::StringView::npos)
            {
                bool bValid = false;
                frame = Engine::Detail::ParsePositiveExitFrameValue(value.data() + suffix + framePrefix.size(), bValid);
                if (!bValid)
                {
                    return DebugCrashKind::None;
                }
            }

            const auto name = value.substr(0, suffix);
            for (const auto& entry : KindNames)
            {
                if (name.compare(entry.Name) == 0)
                {
                    return entry.Kind;
                }
            }
            return DebugCrashKind::None;
        }

        void LogFire(DebugCrashKind kind, uint64_t frame)
        {
            NORVES_LOG_ERROR("DebugCrash", "DEBUG_CRASH_FIRE kind=%s frame=%llu",
                             ToString(kind), static_cast<unsigned long long>(frame));
#if NORVES_ENABLE_LOGGING
            Logging::Logger::GetInstance().Flush();
#endif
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
            NORVES_LOG_INFO("DebugCrash", "DEBUG_CRASH_ARMED kind=%s frame=%llu",
                            ToString(g_kind), static_cast<unsigned long long>(frame));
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
        return g_pendingRenderKind.Load() == DebugCrashKind::None ? nullptr : &g_overlayPass;
    }
} // namespace NorvesLib::Core::Diagnostics

#endif

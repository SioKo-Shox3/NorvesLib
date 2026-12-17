#include "Debug/Stats.h"
#include "Platform/PlatformFile.h"
#include <algorithm>
#include <cmath>
#include <sstream>

#ifdef _WIN32
#include <Windows.h>
#else
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace NorvesLib::Debug
{
    namespace
    {
        uint32_t GetCurrentProfileThreadId()
        {
#ifdef _WIN32
            return static_cast<uint32_t>(::GetCurrentThreadId());
#else
            return static_cast<uint32_t>(syscall(SYS_gettid));
#endif
        }

        void UpdateFrameTotals(FrameProfile &profile)
        {
            profile.CPUFrameTimeMs = std::max(profile.GameThreadTimeMs, profile.RenderThreadTimeMs);
            profile.TotalFrameTimeMs = std::max(profile.CPUFrameTimeMs, profile.GPUFrameTimeMs);
        }

        uint64_t GetTraceTimestampUs()
        {
            auto now = std::chrono::system_clock::now();
            return static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
        }

        void WriteCsvString(std::ostream& stream, const String& value)
        {
            stream << '"';
            for (size_t i = 0; i < value.size(); ++i)
            {
                const char ch = static_cast<char>(value[i]);
                if (ch == '"')
                {
                    stream << "\"\"";
                }
                else
                {
                    stream << ch;
                }
            }
            stream << '"';
        }
    } // namespace

#if NORVES_ENABLE_STATS

    ScopedStat::~ScopedStat()
    {
        StatsManager::Get().RecordScopeTicks(m_Name, m_Category, m_StartTicks, FrameTimeline::NowTicks());
    }

#endif // NORVES_ENABLE_STATS

    String FrameProfile::ToString() const
    {
        std::ostringstream oss;
        oss << "=== Frame Profile ===\n";
        oss << "Frame: " << FrameNumber << "\n";
        oss << "FPS: " << FPS << " (DeltaTime: " << DeltaTime * 1000.0f << " ms)\n";
        oss << "CPU:\n";
        oss << "  GameThread: " << GameThreadTimeMs << " ms\n";
        oss << "  RenderPrepare: " << RenderPrepareTimeMs << " ms\n";
        oss << "  RenderThread: " << RenderThreadTimeMs << " ms\n";
        oss << "  RenderFrame: " << RenderFrameTimeMs << " ms\n";
        oss << "  CPU Frame: " << CPUFrameTimeMs << " ms\n";
        oss << "GPU: " << GPUFrameTimeMs << " ms\n";
        oss << "Total Frame: " << TotalFrameTimeMs << " ms\n";
        oss << "Draw Calls: " << DrawCalls << "\n";
        oss << "Triangles: " << TrianglesRendered << "\n";
        oss << "Visible Objects: " << VisibleObjects << " (Batches: " << BatchCount << ")\n";

        if (!Events.empty())
        {
            oss << "Scopes:\n";
            for (const auto &event : Events)
            {
                oss << "  [" << event.Category.c_str() << "] " << event.Name.c_str()
                    << ": " << event.DurationMs << " ms"
                    << " (T:" << event.ThreadId << ")\n";
            }
        }

        return String(oss.str());
    }

    String RenderingStats::ToString() const
    {
        std::ostringstream oss;
        oss << "=== Rendering Stats ===\n";
        oss << "Frame: " << FrameNumber << "\n";
        oss << "FPS: " << FPS << " (DeltaTime: " << DeltaTime * 1000.0f << " ms)\n";
        oss << "Draw Calls: " << DrawCalls << " (Instanced: " << InstancedDrawCalls
            << ", Saved: " << SavedDrawCalls << ")\n";
        oss << "Triangles: " << TrianglesRendered << "\n";
        oss << "Visible Objects: " << VisibleObjects << " (Batches: " << BatchCount << ")\n";
        oss << "RenderGraph: barriers=" << RenderGraphBarrierCount
            << " transientAcquires=" << RenderGraphTransientAcquireCount << "\n";
        oss << "SkinningCompute: droppedInstances=" << SkinningComputeDroppedInstances << "\n";
        oss << "Timings:\n";
        oss << "  Collection: " << CollectionTimeMs << " ms\n";
        oss << "  Culling: " << CullingTimeMs << " ms\n";
        oss << "  Batching: " << BatchingTimeMs << " ms\n";
        oss << "  Command Gen: " << CommandGenerationTimeMs << " ms\n";
        oss << "  GameThread: " << GameThreadTimeMs << " ms\n";
        oss << "  RenderThread: " << RenderThreadTimeMs << " ms\n";
        oss << "  RenderFrame: " << RenderFrameTimeMs << " ms\n";
        oss << "  GPU: " << GPUTimeMs << " ms\n";
        oss << "  Total Frame: " << TotalFrameTimeMs << " ms\n";
        return String(oss.str());
    }

    String MemoryStats::ToString() const
    {
        std::ostringstream oss;
        oss << "=== Memory Stats ===\n";
        oss << "Current Usage: " << (CurrentUsage / 1024.0 / 1024.0) << " MB\n";
        oss << "Peak Usage: " << (PeakUsage / 1024.0 / 1024.0) << " MB\n";
        oss << "Total Allocated: " << (TotalAllocated / 1024.0 / 1024.0) << " MB\n";
        oss << "Total Freed: " << (TotalFreed / 1024.0 / 1024.0) << " MB\n";
        oss << "Allocation Count: " << AllocationCount << "\n";
        oss << "Deallocation Count: " << DeallocationCount << "\n";
        return String(oss.str());
    }

    StatsManager& StatsManager::Get()
    {
        static StatsManager instance;
        return instance;
    }

    bool StatsManager::StartTrace(const String& outputPath)
    {
#if NORVES_ENABLE_STATS
        NorvesLib::Thread::ScopedLock lock(m_Mutex);

        if (m_TraceFile != nullptr)
        {
            std::fflush(m_TraceFile);
            std::fclose(m_TraceFile);
            m_TraceFile = nullptr;
        }

        m_TraceOutputPath = outputPath.empty() ? String("NorvesLib.trace.csv") : outputPath;

        try
        {
            const StringView tracePath(m_TraceOutputPath.data(), m_TraceOutputPath.size());
            const size_t lastSeparator = tracePath.find_last_of("/\\");
            if (lastSeparator != StringView::npos && lastSeparator != 0)
            {
                // ドライブの根を相対パスに変えないよう、末尾の区切りも含める。
                const String parent = m_TraceOutputPath.Substring(0, lastSeparator + 1);
                if (!Core::Platform::CreateDirectories(parent).bSuccess)
                {
                    m_bTraceActive.Store(false, std::memory_order_release);
                    return false;
                }
            }

            // Windows のテキストモードで従来どおり LF を CRLF に変換する。
            m_TraceFile = Core::Platform::OpenFileUtf8(m_TraceOutputPath, "w");
        }
        catch (...)
        {
            m_bTraceActive.Store(false, std::memory_order_release);
            return false;
        }

        if (m_TraceFile == nullptr)
        {
            m_bTraceActive.Store(false, std::memory_order_release);
            return false;
        }

        m_FrameProfile.Reset();
        m_RenderingStats.Reset();
        WriteTraceHeader();
        m_bTraceActive.Store(true, std::memory_order_release);
        return true;
#else
        (void)outputPath;
        return false;
#endif
    }

    void StatsManager::StopTrace()
    {
#if NORVES_ENABLE_STATS
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        m_bTraceActive.Store(false, std::memory_order_release);

        if (m_TraceFile != nullptr)
        {
            std::fflush(m_TraceFile);
            std::fclose(m_TraceFile);
            m_TraceFile = nullptr;
        }
#endif
    }

    String StatsManager::GetTraceOutputPath() const
    {
#if NORVES_ENABLE_STATS
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        return m_TraceOutputPath;
#else
        return String{};
#endif
    }

    FrameProfile StatsManager::GetFrameProfileSnapshot() const
    {
#if NORVES_ENABLE_STATS
        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        return m_FrameProfile;
#else
        return FrameProfile{};
#endif
    }

    void StatsManager::BeginFrame(uint64_t frameNumber, float deltaTime)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)frameNumber;
            (void)deltaTime;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_FrameProfile.Reset();
        m_FrameProfile.FrameNumber = frameNumber;
        m_FrameProfile.DeltaTime = deltaTime;
        m_FrameProfile.FPS = deltaTime > 0.0f ? 1.0f / deltaTime : 0.0f;

        m_RenderingStats.FrameNumber = frameNumber;
        m_RenderingStats.DeltaTime = deltaTime;
        m_RenderingStats.FPS = m_FrameProfile.FPS;
#else
        (void)frameNumber;
        (void)deltaTime;
#endif
    }

    void StatsManager::EndFrame()
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        UpdateFrameTotals(m_FrameProfile);

        m_RenderingStats.GameThreadTimeMs = m_FrameProfile.GameThreadTimeMs;
        m_RenderingStats.RenderThreadTimeMs = m_FrameProfile.RenderThreadTimeMs;
        m_RenderingStats.RenderFrameTimeMs = m_FrameProfile.RenderFrameTimeMs;
        m_RenderingStats.GPUTimeMs = m_FrameProfile.GPUFrameTimeMs;
        m_RenderingStats.TotalFrameTimeMs = m_FrameProfile.TotalFrameTimeMs;

        WriteFrameTraceLine();
#endif
    }

    void StatsManager::RecordScope(const char* name, const char* category, float durationMs)
    {
#if NORVES_ENABLE_STATS
        // タイムラインへは、終わりを今・始まりを長さだけ前として書く(ロックの外。CSV の有無に関係なく)
        if (m_FrameTimeline.IsEnabled())
        {
            const int64_t endTicks = FrameTimeline::NowTicks();
            const double safeDurationMs = (std::isfinite(durationMs) && durationMs > 0.0f) ? static_cast<double>(durationMs) : 0.0;
            const int64_t durationTicks = static_cast<int64_t>(
                safeDurationMs * static_cast<double>(FrameTimeline::TicksPerSecond()) / 1000.0);
            m_FrameTimeline.WriteScope(name, category, endTicks - durationTicks, endTicks);
        }

        RecordTraceScope(name, category, durationMs);
#else
        (void)name;
        (void)category;
        (void)durationMs;
#endif
    }

#if NORVES_ENABLE_STATS
    void StatsManager::RecordScopeTicks(const char* name, const char* category, int64_t startTicks, int64_t endTicks)
    {
        m_FrameTimeline.WriteScope(name, category, startTicks, endTicks);

        if (!IsTraceActive())
        {
            return;
        }

        // CSV の長さは今までと同じく µs に切り捨ててから ms にする
        const int64_t elapsedTicks = endTicks > startTicks ? endTicks - startTicks : 0;
        const int64_t elapsedUs = elapsedTicks * 1000000 / FrameTimeline::TicksPerSecond();
        RecordTraceScope(name, category, static_cast<float>(elapsedUs) * 0.001f);
    }

    void StatsManager::RecordTraceScope(const char* name, const char* category, float durationMs)
    {
        if (!IsTraceActive())
        {
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        ProfileEvent event;
        event.Name = name ? String(name) : String{};
        event.Category = category ? String(category) : String{};
        event.DurationMs = durationMs;
        event.ThreadId = GetCurrentProfileThreadId();
        // FrameProfile::Events は先頭の MaxFrameProfileEvents 件までしか持たない。
        // トレースへは全件を書く（系・チャンクごとの区間を、名前ごとに集計できるようにするため）
        if (m_FrameProfile.Events.size() < Detail::MaxFrameProfileEvents)
        {
            m_FrameProfile.Events.push_back(event);
        }
        WriteScopeTraceLine(event);
    }
#endif // NORVES_ENABLE_STATS

    void StatsManager::RecordGPUScope(uint64_t frameNumber, const char* name, float durationMs)
    {
#if NORVES_ENABLE_STATS
        // タイムラインの GPU のトラックへも長さを渡す(ロックの外)
        if (name != nullptr)
        {
            m_FrameTimeline.WriteGPUSample(frameNumber, name, durationMs);
        }

        if (!IsTraceActive())
        {
            (void)frameNumber;
            (void)name;
            (void)durationMs;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        // GPUの区間は数フレーム遅れて完了するため、CPUのフレームの Events には混ぜず、
        // 区間を記録したフレームの番号で直接トレースへ書く。
        WriteGPUScopeTraceLine(frameNumber, name ? String(name) : String{}, durationMs);
#else
        (void)frameNumber;
        (void)name;
        (void)durationMs;
#endif
    }

    void StatsManager::SetGameThreadTimeMs(float timeMs)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)timeMs;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_FrameProfile.GameThreadTimeMs = timeMs;
        UpdateFrameTotals(m_FrameProfile);
        m_RenderingStats.GameThreadTimeMs = timeMs;
#else
        (void)timeMs;
#endif
    }

    void StatsManager::SetFixedStepDroppedStepsTotal(uint64_t total)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)total;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_RenderingStats.FixedStepDroppedStepsTotal = total;
#else
        (void)total;
#endif
    }

    void StatsManager::SetRenderPrepareTimeMs(float timeMs)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)timeMs;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_FrameProfile.RenderPrepareTimeMs = timeMs;
        m_RenderingStats.CommandGenerationTimeMs = timeMs;
#else
        (void)timeMs;
#endif
    }

    void StatsManager::SetRenderThreadTimeMs(float timeMs)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)timeMs;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_FrameProfile.RenderThreadTimeMs = timeMs;
        UpdateFrameTotals(m_FrameProfile);
        m_RenderingStats.RenderThreadTimeMs = timeMs;
#else
        (void)timeMs;
#endif
    }

    void StatsManager::SetRenderFrameTimeMs(float timeMs)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)timeMs;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_FrameProfile.RenderFrameTimeMs = timeMs;
        m_RenderingStats.RenderFrameTimeMs = timeMs;
#else
        (void)timeMs;
#endif
    }

    void StatsManager::SetGPUFrameTimeMs(float timeMs)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)timeMs;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        m_FrameProfile.GPUFrameTimeMs = timeMs;
        UpdateFrameTotals(m_FrameProfile);
        m_RenderingStats.GPUTimeMs = timeMs;
#else
        (void)timeMs;
#endif
    }

    void StatsManager::UpdateRenderingStats(const RenderingStats &stats)
    {
#if NORVES_ENABLE_STATS
        if (!IsTraceActive())
        {
            (void)stats;
            return;
        }

        NorvesLib::Thread::ScopedLock lock(m_Mutex);
        if (!IsTraceActive())
        {
            return;
        }

        // 累計はゲームスレッドが SetFixedStepDroppedStepsTotal で書くので、描画側の統計で上書きしない。
        const uint64_t fixedStepDroppedStepsTotal = m_RenderingStats.FixedStepDroppedStepsTotal;
        m_RenderingStats = stats;
        m_RenderingStats.FixedStepDroppedStepsTotal = fixedStepDroppedStepsTotal;
        m_FrameProfile.DrawCalls = stats.DrawCalls;
        m_FrameProfile.TrianglesRendered = stats.TrianglesRendered;
        m_FrameProfile.VisibleObjects = stats.VisibleObjects;
        m_FrameProfile.BatchCount = stats.BatchCount;
        m_FrameProfile.InstancedDrawCalls = stats.InstancedDrawCalls;
        m_FrameProfile.SavedDrawCalls = stats.SavedDrawCalls;
        m_FrameProfile.CullingTimeMs = stats.CullingTimeMs;
        m_FrameProfile.BatchingTimeMs = stats.BatchingTimeMs;
        m_FrameProfile.RenderPrepareTimeMs = stats.CommandGenerationTimeMs;
        m_FrameProfile.RenderFrameTimeMs = stats.RenderFrameTimeMs;
        m_FrameProfile.GPUFrameTimeMs = stats.GPUTimeMs;
        UpdateFrameTotals(m_FrameProfile);
#else
        (void)stats;
#endif
    }

    void StatsManager::WriteTraceHeader()
    {
#if NORVES_ENABLE_STATS
        if (m_TraceFile != nullptr)
        {
            std::ostringstream line;
            line << "Type,Frame,TimestampUs,ThreadId,Category,Name,DurationMs,"
                    "GameThreadMs,RenderPrepareMs,RenderThreadMs,RenderFrameMs,"
                    "CPUFrameMs,GPUFrameMs,TotalFrameMs,DrawCalls,Triangles,VisibleObjects,Batches,"
                    "RenderGraphBarriers,RenderGraphTransientAcquires,InstancedDrawCalls,"
                    "SavedDrawCalls,CullingTimeMs,BatchingTimeMs,SkinningComputeDroppedInstances\n";
            const auto text = line.str();
            std::fwrite(text.data(), 1, text.size(), m_TraceFile);
        }
#endif
    }

    void StatsManager::WriteFrameTraceLine()
    {
#if NORVES_ENABLE_STATS
        if (m_TraceFile == nullptr)
        {
            return;
        }

        std::ostringstream line;
        line << "Frame,"
             << m_FrameProfile.FrameNumber << ','
             << GetTraceTimestampUs() << ','
             << GetCurrentProfileThreadId() << ',';
        WriteCsvString(line, String("Frame"));
        line << ',';
        WriteCsvString(line, String("Frame"));
        line << ",,"
             << m_FrameProfile.GameThreadTimeMs << ','
             << m_FrameProfile.RenderPrepareTimeMs << ','
             << m_FrameProfile.RenderThreadTimeMs << ','
             << m_FrameProfile.RenderFrameTimeMs << ','
             << m_FrameProfile.CPUFrameTimeMs << ','
             << m_FrameProfile.GPUFrameTimeMs << ','
             << m_FrameProfile.TotalFrameTimeMs << ','
             << m_FrameProfile.DrawCalls << ','
             << m_FrameProfile.TrianglesRendered << ','
             << m_FrameProfile.VisibleObjects << ','
             << m_FrameProfile.BatchCount << ','
             << m_RenderingStats.RenderGraphBarrierCount << ','
             << m_RenderingStats.RenderGraphTransientAcquireCount << ','
             << m_FrameProfile.InstancedDrawCalls << ','
             << m_FrameProfile.SavedDrawCalls << ','
             << m_FrameProfile.CullingTimeMs << ','
             << m_FrameProfile.BatchingTimeMs << ','
             << m_RenderingStats.SkinningComputeDroppedInstances << '\n';
        const auto text = line.str();
        std::fwrite(text.data(), 1, text.size(), m_TraceFile);
        std::fflush(m_TraceFile);
#endif
    }

    void StatsManager::WriteScopeTraceLine(const ProfileEvent& event)
    {
#if NORVES_ENABLE_STATS
        if (m_TraceFile == nullptr)
        {
            return;
        }

        std::ostringstream line;
        line << "Scope,"
             << m_FrameProfile.FrameNumber << ','
             << GetTraceTimestampUs() << ','
             << event.ThreadId << ',';
        WriteCsvString(line, event.Category);
        line << ',';
        WriteCsvString(line, event.Name);
        line << ','
             << event.DurationMs
             << ",,,,,,,,,,,,,\n";
        const auto text = line.str();
        std::fwrite(text.data(), 1, text.size(), m_TraceFile);
#endif
    }

    void StatsManager::WriteGPUScopeTraceLine(uint64_t frameNumber, const String& name, float durationMs)
    {
#if NORVES_ENABLE_STATS
        if (m_TraceFile == nullptr)
        {
            return;
        }

        // Type=GPU の行。Frame は区間を記録したフレームの番号、ThreadId は書いたスレッド（RenderThread）。
        // DurationMs より後ろの列はヘッダーの列の数に合わせて空で埋める。
        std::ostringstream line;
        line << "GPU,"
             << frameNumber << ','
             << GetTraceTimestampUs() << ','
             << GetCurrentProfileThreadId() << ',';
        WriteCsvString(line, String("GPU"));
        line << ',';
        WriteCsvString(line, name);
        line << ','
             << durationMs
             << ",,,,,,,,,,,,,,,,,,\n";
        const auto text = line.str();
        std::fwrite(text.data(), 1, text.size(), m_TraceFile);
#else
        (void)frameNumber;
        (void)name;
        (void)durationMs;
#endif
    }

} // namespace NorvesLib::Debug

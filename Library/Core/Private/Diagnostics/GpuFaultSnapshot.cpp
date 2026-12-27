// デバイス喪失時の故障情報を一度だけ採取し、クラッシュ報告を作るスレッドに公開する。
#include "Diagnostics/GpuFaultSnapshot.h"

#include "Diagnostics/DiagnosticLogRing.h"
#include "Thread/Atomic.h"

#include <algorithm>
#include <thread>

namespace NorvesLib::Core::Diagnostics
{
    namespace
    {
        enum SnapshotState : uint32_t
        {
            Empty,
            Preparing,
            Collecting,
            Complete
        };

        constinit GpuFaultSnapshot g_snapshot{};
        constinit Thread::Atomic<uint32_t> g_state{Empty};

        bool IsLaterPass(const CrashPassBreadcrumb& pass, const CrashPassBreadcrumb& other) noexcept
        {
            // 並列記録では seq の発番順と GPU の実行順が異なるため、グラフとその中の実行順で比べる。
            if (pass.GraphOrdinal != other.GraphOrdinal)
            {
                return pass.GraphOrdinal > other.GraphOrdinal;
            }
            // 同じパスの中では、パス本体と直後に差し込む計算の発番順が実行順になる。
            return pass.ExecutionOrder != other.ExecutionOrder ? pass.ExecutionOrder > other.ExecutionOrder
                                                               : pass.Seq > other.Seq;
        }
    }

    GpuFaultSnapshot* BeginGpuFaultSnapshot(const char* triggerName, int32_t triggerResult,
                                            const char* site, bool bInjected) noexcept
    {
        uint32_t expected = Empty;
        if (!g_state.CompareExchangeStrong(expected, Preparing, std::memory_order_relaxed, std::memory_order_relaxed))
        {
            return nullptr;
        }

        g_snapshot.TriggerName = triggerName;
        g_snapshot.TriggerResult = triggerResult;
        g_snapshot.Site = site;
        g_snapshot.bInjected = bInjected;
        g_snapshot.bCpuLastPassFound = CopyRecentCrashPasses(&g_snapshot.CpuLastPass, 1) != 0;
        g_snapshot.GpuLastPassCheckpoint = -1;
        g_snapshot.FaultStatus = bInjected ? "injected" : "feature_unavailable";
        g_snapshot.CheckpointStatus = bInjected ? "injected" : "extension_unavailable";
        g_state.Store(Collecting, std::memory_order_release);
        return &g_snapshot;
    }

    void CompleteGpuFaultSnapshot(GpuFaultSnapshot& snapshot) noexcept
    {
        snapshot.AddressCount = std::min(snapshot.AddressCount, GpuFaultInfoCapacity);
        snapshot.VendorCount = std::min(snapshot.VendorCount, GpuFaultInfoCapacity);
        snapshot.VendorBinaryBytes = std::min(snapshot.VendorBinaryBytes, GpuFaultVendorBinaryCapacity);
        snapshot.CheckpointCount = std::min(snapshot.CheckpointCount, GpuFaultInfoCapacity);

        snapshot.Gpu.DeviceName[CrashGpuNameBytes - 1] = '\0';
        snapshot.Description[GpuFaultDescriptionBytes - 1] = '\0';
        for (GpuFaultVendorInfo& vendor : snapshot.Vendors)
        {
            vendor.Description[GpuFaultDescriptionBytes - 1] = '\0';
        }

        int32_t lastPass = -1;
        int32_t largestMarker = -1;
        for (uint32_t index = 0; index < snapshot.CheckpointCount; ++index)
        {
            GpuFaultCheckpoint& checkpoint = snapshot.Checkpoints[index];
            checkpoint.Pass = {};
            checkpoint.bPassFound = ReadCrashPass(checkpoint.Marker, checkpoint.Pass);
            if (checkpoint.bPassFound)
            {
                if (lastPass < 0 || IsLaterPass(checkpoint.Pass, snapshot.Checkpoints[lastPass].Pass))
                {
                    lastPass = static_cast<int32_t>(index);
                }
            }
            else if (checkpoint.Marker != 0 &&
                     (largestMarker < 0 || checkpoint.Marker > snapshot.Checkpoints[largestMarker].Marker))
            {
                largestMarker = static_cast<int32_t>(index);
            }
        }
        snapshot.GpuLastPassCheckpoint = lastPass >= 0 ? lastPass : largestMarker;
        g_state.Store(Complete, std::memory_order_release);
    }

    const GpuFaultSnapshot* WaitForGpuFaultSnapshot(uint32_t timeoutMs, bool& bOutComplete) noexcept
    {
        bOutComplete = false;
        uint32_t state = g_state.Load(std::memory_order_acquire);
        if (state == Empty)
        {
            return nullptr;
        }

        // 別スレッドで採取中に報告が始まることがある。採取中にクラッシュしても待ち続けないよう期限を設ける。
        if (state != Complete)
        {
            const uint64_t startNs = GetDiagnosticLogTimestampNs();
            const uint64_t timeoutNs = static_cast<uint64_t>(timeoutMs) * 1'000'000;
            while (GetDiagnosticLogTimestampNs() - startNs < timeoutNs &&
                   g_state.Load(std::memory_order_acquire) != Complete)
            {
                std::this_thread::yield();
            }
            state = g_state.Load(std::memory_order_acquire);
        }

        bOutComplete = state == Complete;
        return state == Preparing ? nullptr : &g_snapshot;
    }
} // namespace NorvesLib::Core::Diagnostics

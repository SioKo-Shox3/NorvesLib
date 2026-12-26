// デバイス喪失時の故障情報と描画パスをクラッシュ報告へ渡す固定長の記録を定義する。
#pragma once

#include "Diagnostics/CrashBreadcrumbs.h"
#include "Diagnostics/CrashReporter.h"

#include <cstdint>
#include <type_traits>

namespace NorvesLib::Core::Diagnostics
{
    inline constexpr uint32_t GpuFaultInfoCapacity = 16;
    inline constexpr uint32_t GpuFaultDescriptionBytes = 256;
    inline constexpr uint32_t GpuFaultVendorBinaryCapacity = 128 * 1024;

    struct GpuFaultAddressInfo
    {
        const char* TypeName;
        int32_t Type;
        uint64_t ReportedAddress;
        uint64_t AddressPrecision;
    };

    struct GpuFaultVendorInfo
    {
        char Description[GpuFaultDescriptionBytes];
        uint64_t FaultCode;
        uint64_t FaultData;
    };

    struct GpuFaultCheckpoint
    {
        const char* QueueName;
        const char* StageName;
        uint32_t Stage;
        /** @brief RecordCrashPass が返した番号 */
        uint64_t Marker;
        // 以下は CompleteGpuFaultSnapshot が履歴を引いて埋める。
        bool bPassFound;
        CrashPassBreadcrumb Pass;
    };

    /**
     * @brief プロセスで最初に検知した GPU の故障の記録
     *
     * 配列内の要素も含め、ポインタの欄にはプログラムの終了まで有効な文字列リテラルだけを入れる。
     * 各 Count は配列に保存した件数、Total はドライバが返した総件数を表す。
     */
    struct GpuFaultSnapshot
    {
        // 採取開始時に確定し、以後は書き換えない。
        const char* TriggerName;
        int32_t TriggerResult;
        const char* Site;
        bool bInjected;
        bool bCpuLastPassFound;
        CrashPassBreadcrumb CpuLastPass;

        // 採取中にデバイス側が埋める。
        CrashGpuInfo Gpu;
        const char* FaultStatus;
        int32_t FaultResult;
        char Description[GpuFaultDescriptionBytes];
        uint32_t AddressCount;
        uint32_t AddressTotal;
        GpuFaultAddressInfo Addresses[GpuFaultInfoCapacity];
        uint32_t VendorCount;
        uint32_t VendorTotal;
        GpuFaultVendorInfo Vendors[GpuFaultInfoCapacity];
        uint64_t VendorBinaryTotalBytes;
        uint32_t VendorBinaryBytes;
        const char* CheckpointStatus;
        uint32_t CheckpointCount;
        uint32_t CheckpointTotal;
        GpuFaultCheckpoint Checkpoints[GpuFaultInfoCapacity];

        /** @brief 採取完了時に選んだ GPU の最後のパスを示す Checkpoints の添え字。該当なしなら -1 */
        int32_t GpuLastPassCheckpoint;
        uint8_t VendorBinary[GpuFaultVendorBinaryCapacity];
    };

    static_assert(std::is_trivially_copyable_v<GpuFaultSnapshot>);
    static_assert(std::is_standard_layout_v<GpuFaultSnapshot>);

    /** @brief プロセスで最初に採取を始めた呼び出しだけに書き込み先を返す。ほかは nullptr。 */
    GpuFaultSnapshot* BeginGpuFaultSnapshot(const char* triggerName, int32_t triggerResult,
                                            const char* site, bool bInjected) noexcept;

    /** @brief 採取を始めたスレッドが一度だけ呼び、履歴と照合した記録を公開する。以後は書き込み禁止。 */
    void CompleteGpuFaultSnapshot(GpuFaultSnapshot& snapshot) noexcept;

    /**
     * @brief 採取の完了を最大 timeoutMs ミリ秒待つ。採取前ならすぐに nullptr を返す。
     *
     * 時間切れの時点で準備中なら nullptr、採取中なら記録を返す。
     * bOutComplete が false のときに読めるのは採取開始時に確定した欄だけ。
     */
    const GpuFaultSnapshot* WaitForGpuFaultSnapshot(uint32_t timeoutMs, bool& bOutComplete) noexcept;
} // namespace NorvesLib::Core::Diagnostics

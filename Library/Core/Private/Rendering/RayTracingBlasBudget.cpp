// BLAS の初回の構築の、フレームごとの予算で選ぶ純関数の実装。
#include "Rendering/RayTracingBlasBudget.h"

namespace NorvesLib::Core::Rendering
{
    uint32_t SelectRayTracingBlasBuildCount(const uint64_t* pendingTriangleCounts,
                                            uint32_t pendingCount,
                                            const RayTracingBlasBuildBudget& budget)
    {
        if (pendingTriangleCounts == nullptr || pendingCount == 0u || budget.MaxBuilds == 0u)
        {
            return 0u;
        }

        // 先頭の 1 本は三角形の予算を超えても選ぶ（大きな幾何が永久に待ち続けないように）
        uint64_t selectedTriangles = pendingTriangleCounts[0];
        uint32_t selected = 1u;
        while (selected < pendingCount && selected < budget.MaxBuilds)
        {
            const uint64_t next = pendingTriangleCounts[selected];
            // 合計 + 次 が上限を超えるかを、足し算のあふれを起こさない形で比べる
            if (selectedTriangles > budget.MaxTriangles || next > budget.MaxTriangles - selectedTriangles)
            {
                break;
            }
            selectedTriangles += next;
            ++selected;
        }
        return selected;
    }
}

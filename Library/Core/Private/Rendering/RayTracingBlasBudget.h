// レイトレーシングの下位の加速構造（BLAS）の初回の構築を、フレームごとの予算（本数と三角形の数）で分けるための選び方。
// RayTracingSceneSubsystem が、まだ BLAS の無い幾何のうちこのフレームに作る物を決めるのに使う純関数。
#pragma once
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /** @brief BLAS の初回の構築の、1 フレームの予算（本数と三角形の数） */
    struct RayTracingBlasBuildBudget
    {
        uint32_t MaxBuilds = 2u;            // 1 フレームに作る本数の上限（0 なら何も作らない）
        uint64_t MaxTriangles = 1000000ull; // 1 フレームに作る三角形の合計の上限
    };

    /**
     * @brief 初回の構築を待つ幾何の列（出てきた順の三角形の数）から、このフレームに作る先頭の本数を返す
     *
     * 先頭から順に、本数と三角形の合計が予算に収まる間だけ選び、収まらない最初の物で止める（それ以降は次のフレームへ回す）。
     * 先頭の 1 本は三角形の予算を超えても選ぶ（大きな物が永久に残らないように）。MaxBuilds が 0 なら 0。
     * 同じ入力には同じ答えを返す。
     */
    uint32_t SelectRayTracingBlasBuildCount(const uint64_t* pendingTriangleCounts,
                                            uint32_t pendingCount,
                                            const RayTracingBlasBuildBudget& budget);
}

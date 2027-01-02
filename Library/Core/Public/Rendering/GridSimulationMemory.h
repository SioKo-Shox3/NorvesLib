#pragma once

#include "Rendering/GridSimulationTypes.h"

namespace NorvesLib::Core::Rendering
{
    struct GridSimulationMemorySettings
    {
        // 1 つの GridSimulation が持つ画像の合計の上限（バイト）。既定値は仮の値。0 なら画像を 1 枚も持たない。
        uint64_t LimitBytes = 512ull * 1024ull * 1024ull;
    };

    /** @brief 今の割り振りの要約。 */
    struct GridSimulationMemoryState
    {
        uint64_t LimitBytes = 0u;
        uint64_t UsedBytes = 0u; // 画像を持っている領域の合計バイト数
        uint32_t ResidentDomains = 0u; // 画像を持っている領域の数
        uint32_t RefusedDomains = 0u; // 更新したいが、上限に収まらず画像を持てない領域の数
    };

    /** @brief 割り振りを決めるための、領域 1 つ分の情報。登録順に並べる。 */
    struct GridSimulationMemoryEntry
    {
        uint64_t Bytes = 0u; // この領域の画像の合計バイト数
        uint64_t LastUse = 0u; // 最後に更新した順番。大きいほど新しい
        bool bResident = false; // 今、画像を持っている
        bool bWanted = false; // このフレームに更新したい
    };

    enum class GridSimulationMemoryAction : uint8_t
    {
        None,   // 画像を持たず、更新もしない
        Keep,   // 持っている画像をそのまま使う
        Create, // 新しく画像を作ってよい
        Evict,  // 持っている画像を外す
        Refuse  // 更新したいが、上限に収まらないので作らない
    };

    /** @brief 各領域の扱いを outActions に書き、残す画像と作る画像の合計バイト数を返す。合計は limitBytes を超えない。
     *  更新対象の画像を優先して残し、次に新規作成を登録順に判定し、残りの容量に更新対象外の画像を残す。
     *  既存の画像は各組で古い順に外す。更新対象の画像を外したら、更新対象外の画像もすべて外す。
     *  入出力の件数が異なるか、GridSimulationMaxDomains を超えたら、出力をすべて None にして 0 を返す。
     */
    uint64_t PlanGridSimulationMemory(Container::Span<const GridSimulationMemoryEntry> entries, uint64_t limitBytes,
        Container::Span<GridSimulationMemoryAction> outActions);
} // 名前空間 NorvesLib::Core::Rendering

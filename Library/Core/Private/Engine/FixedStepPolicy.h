#pragma once

#include "Engine/FixedStepFrameTiming.h"

#include <cstdint>
#include <limits>

namespace NorvesLib::Core::Engine::Detail
{
    // 取りこぼしが続くときの警告間隔は、仮に 5 秒とする。
    inline constexpr int64_t FixedStepDropLogIntervalNanoseconds = 5'000'000'000;

    struct FixedStepDropReportState
    {
        uint64_t TotalDroppedSteps = 0;
        int64_t NanosecondsSinceLog = 0;
        bool bLogged = false;
    };

    struct FixedStepDropReport
    {
        bool bLog = false;
        uint64_t DroppedSteps = 0;
        uint64_t TotalDroppedSteps = 0;
    };

    inline FixedStepDropReport ObserveFixedStepAdvance(
        FixedStepDropReportState& state, const FixedStepAdvanceResult& result, int64_t rawDeltaNanoseconds,
        int64_t intervalNanoseconds = FixedStepDropLogIntervalNanoseconds)
    {
        // 一時停止中も警告の間隔には実際の経過時間を使う。
        if (rawDeltaNanoseconds > 0)
        {
            constexpr int64_t maxTime = std::numeric_limits<int64_t>::max();
            state.NanosecondsSinceLog = state.NanosecondsSinceLog > maxTime - rawDeltaNanoseconds
                ? maxTime
                : state.NanosecondsSinceLog + rawDeltaNanoseconds;
        }

        if (result.Status != EFixedStepAdvanceStatus::Advanced || result.DroppedSteps == 0)
        {
            return {false, 0, state.TotalDroppedSteps};
        }

        constexpr uint64_t maxSteps = std::numeric_limits<uint64_t>::max();
        state.TotalDroppedSteps = state.TotalDroppedSteps > maxSteps - result.DroppedSteps
            ? maxSteps
            : state.TotalDroppedSteps + result.DroppedSteps;

        const bool bLog = !state.bLogged || state.NanosecondsSinceLog >= intervalNanoseconds;
        if (bLog)
        {
            state.bLogged = true;
            state.NanosecondsSinceLog = 0;
        }
        return {bLog, result.DroppedSteps, state.TotalDroppedSteps};
    }
} // namespace NorvesLib::Core::Engine::Detail

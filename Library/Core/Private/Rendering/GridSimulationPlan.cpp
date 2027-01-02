#include "Rendering/GridSimulationPlan.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    uint32_t GetGridSimulationStepLimit(const GridSimulationDomainDesc& desc, uint32_t maxStepsPerFrame)
    {
        const uint32_t limit = std::min(maxStepsPerFrame, GridSimulationMaxStepsPerFrame);
        const uint32_t perStep = GetGridSimulationDispatchesPerStep(desc);
        if (perStep == 0)
        {
            return limit;
        }
        const uint32_t move = GetGridSimulationMoveDispatches(desc);
        const uint32_t remaining = desc.MaxDispatchesPerFrame > move ? desc.MaxDispatchesPerFrame - move : 0u;
        return std::min(limit, remaining / perStep);
    }

    namespace
    {
        bool ConvertShift(int64_t shift, int64_t divisor, int32_t& outShift)
        {
            const int64_t cells = shift / divisor;
            if (shift % divisor != 0 || cells < std::numeric_limits<int32_t>::min() ||
                cells > std::numeric_limits<int32_t>::max())
            {
                return false;
            }
            outShift = static_cast<int32_t>(cells);
            return true;
        }

        uint8_t OtherBuffer(uint8_t current)
        {
            return static_cast<uint8_t>(1u - current);
        }

        void RecordWrite(GridSimulationPlan& plan, GridSimulationBufferRef target)
        {
            plan.CurrentBuffer[target.Grid] = target.Buffer;
            plan.bAtNewOrigin[target.Grid][target.Buffer] = true;
            plan.bWritten[target.Grid][target.Buffer] = true;
        }

        bool AppendWindows(const GridSimulationPlanInput& input, bool* bTwoBuffers, GridSimulationPlan& plan)
        {
            const auto& desc = *input.Domain;
            const bool bMoveXZ = !input.bReset && (input.ShiftX != 0 || input.ShiftZ != 0);
            const bool bMoveY = !input.bReset && input.ShiftY != 0;
            if (((bMoveXZ || bMoveY) && !desc.bWorldWindow) || (bMoveY && !GridSimulationHas3DGrid(desc)))
            {
                return false;
            }

            for (uint8_t grid = 0; grid < desc.Grids.size(); ++grid)
            {
                bTwoBuffers[grid] = GridSimulationGridHasTwoBuffers(desc, grid);
                const uint8_t current = input.CurrentBuffer[grid];
                if (current > (bTwoBuffers[grid] ? 1u : 0u) || desc.Grids[grid].Format > GridSimulationFormat::RGBA32F)
                {
                    return false;
                }
                plan.CurrentBuffer[grid] = current;
                const bool b3D = desc.Grids[grid].Dimension == GridSimulationDimension::Grid3D;
                const bool bMove = bMoveXZ || (b3D && bMoveY);
                if (!input.bReset && !bMove)
                {
                    plan.bAtNewOrigin[grid][0] = true;
                    plan.bAtNewOrigin[grid][1] = bTwoBuffers[grid];
                    continue;
                }

                GridSimulationDispatch window;
                window.Kind = GridSimulationDispatchKind::Window;
                window.ReadCount = 1;
                window.WriteCount = 1;
                window.Width = GetGridSimulationGridWidth(desc, grid);
                window.Height = GetGridSimulationGridHeight(desc, grid);
                window.Depth = GetGridSimulationGridDepth(desc, grid);
                window.bWindowReset = input.bReset;

                GridSimulationDispatch shifted = window;
                if (bMove)
                {
                    const int64_t divisor = 1LL << desc.Grids[grid].DownsampleShift;
                    if (!ConvertShift(input.ShiftX, divisor, shifted.WindowShift[0]) ||
                        !ConvertShift(input.ShiftZ, divisor, shifted.WindowShift[1]) ||
                        (b3D && !ConvertShift(input.ShiftY, divisor, shifted.WindowShift[2])))
                    {
                        return false;
                    }
                    shifted.Writes[0] = {grid, GridSimulationWorkBuffer};
                }

                // 移動時は各画像をずらして作業画像に写し、移動量 0 で元の番号に書き戻す。
                const auto append = [&](uint8_t buffer)
                {
                    if (bMove)
                    {
                        shifted.Reads[0] = {grid, buffer};
                        plan.Dispatches.push_back(shifted);
                    }
                    window.Reads[0] = {grid, bMove ? GridSimulationWorkBuffer : buffer};
                    window.Writes[0] = {grid, buffer};
                    plan.Dispatches.push_back(window);
                    plan.bWritten[grid][buffer] = true;
                    plan.bAtNewOrigin[grid][buffer] = true;
                };
                if (bTwoBuffers[grid])
                {
                    append(OtherBuffer(current));
                }
                append(current);
            }
            return true;
        }

        // 格子の名前は段ごとに一度だけ引き、画像番号は実行のたびに決める。
        struct StageGrids
        {
            uint8_t Reads[GridSimulationMaxStageReads];
            uint8_t Writes[GridSimulationMaxStageWrites];
        };

        void AppendStage(const GridSimulationDomainDesc& desc, uint32_t step, uint32_t stageIndex,
            const StageGrids& grids, const bool* bTwoBuffers, GridSimulationPlan& plan)
        {
            const auto& stage = desc.Stages[stageIndex];
            GridSimulationDispatch dispatch;
            dispatch.StageIndex = stageIndex;
            dispatch.StepIndex = step;
            dispatch.ReadCount = static_cast<uint32_t>(stage.Reads.size());
            dispatch.WriteCount = static_cast<uint32_t>(stage.Writes.size());
            dispatch.Width = GetGridSimulationGridWidth(desc, grids.Writes[0]);
            dispatch.Height = GetGridSimulationGridHeight(desc, grids.Writes[0]);
            dispatch.Depth = GetGridSimulationGridDepth(desc, grids.Writes[0]);

            for (uint32_t iteration = 0; iteration < stage.Iterations; ++iteration)
            {
                dispatch.IterationIndex = iteration;
                for (uint32_t i = 0; i < dispatch.ReadCount; ++i)
                {
                    const uint8_t grid = grids.Reads[i];
                    const uint8_t current = plan.CurrentBuffer[grid];
                    const bool bPrevious = stage.Reads[i].Buffer == GridSimulationBufferSelect::Previous;
                    dispatch.Reads[i] = {grid, bPrevious ? OtherBuffer(current) : current};
                }
                for (uint32_t i = 0; i < dispatch.WriteCount; ++i)
                {
                    const uint8_t grid = grids.Writes[i];
                    const uint8_t current = plan.CurrentBuffer[grid];
                    dispatch.Writes[i] = {grid, bTwoBuffers[grid] ? OtherBuffer(current) : current};
                }
                plan.Dispatches.push_back(dispatch);
                for (uint32_t i = 0; i < dispatch.WriteCount; ++i)
                {
                    RecordWrite(plan, dispatch.Writes[i]);
                }
            }
        }
    } // 無名名前空間

    bool BuildGridSimulationPlan(const GridSimulationPlanInput& input, GridSimulationPlan& outPlan)
    {
        // 前回の配列の容量を使い回し、途中で失敗した場合は空の出力を残す。
        GridSimulationPlan plan;
        plan.Dispatches.swap(outPlan.Dispatches);
        plan.Dispatches.clear();
        outPlan = {};

        Container::String error;
        if (!input.Domain || input.StepCount > GridSimulationMaxStepsPerFrame ||
            !ValidateGridSimulationDomain(*input.Domain, error))
        {
            return false;
        }
        const auto& desc = *input.Domain;
        StageGrids grids[GridSimulationMaxStagesPerDomain];
        for (uint32_t s = 0; s < desc.Stages.size(); ++s)
        {
            const auto& stage = desc.Stages[s];
            for (uint32_t i = 0; i < stage.Reads.size(); ++i)
            {
                const auto& read = stage.Reads[i];
                if (read.Buffer != GridSimulationBufferSelect::Current &&
                    read.Buffer != GridSimulationBufferSelect::Previous)
                {
                    return false;
                }
                grids[s].Reads[i] = static_cast<uint8_t>(FindGridSimulationGrid(desc, read.Grid));
            }
            for (uint32_t i = 0; i < stage.Writes.size(); ++i)
            {
                grids[s].Writes[i] = static_cast<uint8_t>(FindGridSimulationGrid(desc, stage.Writes[i]));
            }
        }

        bool bTwoBuffers[GridSimulationMaxGridsPerDomain] = {};
        const uint32_t windows = input.bReset ? GetGridSimulationResetDispatches(desc) :
            (input.ShiftX || input.ShiftZ || input.ShiftY) ? GetGridSimulationMoveDispatches(desc) : 0u;
        plan.Dispatches.reserve(windows + input.StepCount * GetGridSimulationDispatchesPerStep(desc));
        if (!AppendWindows(input, bTwoBuffers, plan))
        {
            return false;
        }
        for (uint32_t step = 0; step < input.StepCount; ++step)
        {
            for (uint32_t s = 0; s < desc.Stages.size(); ++s)
            {
                AppendStage(desc, step, s, grids[s], bTwoBuffers, plan);
            }
        }
        if (plan.Dispatches.size() > desc.MaxDispatchesPerFrame)
        {
            return false;
        }
        outPlan = std::move(plan);
        return true;
    }
} // 名前空間 NorvesLib::Core::Rendering

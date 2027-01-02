#include "Rendering/GridSimulationTypes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        template<size_t N>
        bool AllFinite(const float (&values)[N])
        {
            for (float value : values)
            {
                if (!std::isfinite(value))
                {
                    return false;
                }
            }
            return true;
        }

        Container::String QuotedName(Identity name)
        {
            return name.IsValid() ? "「" + name.ToString() + "」" : Container::String("（名前なし）");
        }

        bool ValidateStage(const GridSimulationDomainDesc& desc, uint32_t stageIndex, Container::String& outError)
        {
            const auto& stage = desc.Stages[stageIndex];
            const auto fail = [&](const Container::String& reason)
            {
                outError = "領域" + QuotedName(desc.Name) + "の段" + QuotedName(stage.Name) + reason;
                return false;
            };
            if (!stage.Name.IsValid())
            {
                return fail("に有効な名前を指定してください。");
            }
            if (FindGridSimulationStage(desc, stage.Name) != static_cast<int32_t>(stageIndex))
            {
                return fail("の名前が重複しています。");
            }
            if (stage.ShaderPath.empty())
            {
                return fail("に計算シェーダーのパスを指定してください。");
            }
            if (stage.Writes.empty() || stage.Writes.size() > GridSimulationMaxStageWrites)
            {
                return fail("で書く格子の数は 1〜4 個にしてください。");
            }
            if (stage.Reads.size() > GridSimulationMaxStageReads)
            {
                return fail("で読む格子の数は 8 個までです。");
            }
            if (stage.Iterations == 0 || stage.Iterations > GridSimulationMaxStageIterations)
            {
                return fail("の繰り返し回数は 1〜256 回にしてください。");
            }
            if (stage.Constants.size() > GridSimulationMaxStageConstantBytes || stage.Constants.size() % 16 != 0)
            {
                return fail("の定数のサイズは 256 バイト以下で 16 の倍数にしてください。");
            }

            bool written[GridSimulationMaxGridsPerDomain] = {};
            const GridSimulationGridDesc* firstWrite = nullptr;
            for (size_t i = 0; i < stage.Writes.size(); ++i)
            {
                const Identity name = stage.Writes[i];
                const int32_t index = FindGridSimulationGrid(desc, name);
                if (index < 0)
                {
                    return fail("が書く格子" + QuotedName(name) + "は登録されていません。");
                }
                if (written[index])
                {
                    return fail("の書き先に格子" + QuotedName(name) + "が重複しています。");
                }
                written[index] = true;
                const auto& grid = desc.Grids[index];
                if (!firstWrite)
                {
                    firstWrite = &grid;
                }
                else if (grid.Dimension != firstWrite->Dimension)
                {
                    return fail("が書く格子" + QuotedName(firstWrite->Name) + "と格子" +
                        QuotedName(name) + "の次元が異なります。");
                }
                else if (grid.DownsampleShift != firstWrite->DownsampleShift)
                {
                    return fail("が書く格子" + QuotedName(firstWrite->Name) + "と格子" +
                        QuotedName(name) + "の解像度が異なります。");
                }
            }

            bool readCurrent[GridSimulationMaxGridsPerDomain] = {};
            bool readPrevious[GridSimulationMaxGridsPerDomain] = {};
            for (const auto& read : stage.Reads)
            {
                const int32_t index = FindGridSimulationGrid(desc, read.Grid);
                if (read.Buffer != GridSimulationBufferSelect::Current && read.Buffer != GridSimulationBufferSelect::Previous)
                {
                    return fail("が読む格子" + QuotedName(read.Grid) + "の画像の指定が不正です。");
                }
                if (index < 0)
                {
                    return fail("が読む格子" + QuotedName(read.Grid) + "は登録されていません。");
                }
                const bool bPrevious = read.Buffer == GridSimulationBufferSelect::Previous;
                bool& bRead = bPrevious ? readPrevious[index] : readCurrent[index];
                if (bRead)
                {
                    return fail("が格子" + QuotedName(read.Grid) + "の同じ画像を二度読んでいます。");
                }
                bRead = true;
                if (bPrevious && written[index])
                {
                    return fail("では書き先の格子" + QuotedName(read.Grid) + "の前の画像を読めません。");
                }
                if (bPrevious && !GridSimulationGridHasTwoBuffers(desc, index))
                {
                    return fail("が読む格子" + QuotedName(read.Grid) + "には前の画像がありません。");
                }
            }
            return true;
        }
    } // 無名名前空間

    bool ValidateGridSimulationDomain(const GridSimulationDomainDesc& desc, Container::String& outError)
    {
        outError.clear();
        const auto fail = [&](const Container::String& reason)
        {
            outError = "領域" + QuotedName(desc.Name) + reason;
            return false;
        };
        if (!desc.Name.IsValid())
        {
            return fail("に有効な名前を指定してください。");
        }
        if (desc.Width < GridSimulationMinResolution || desc.Width > GridSimulationMaxResolution ||
            desc.Height < GridSimulationMinResolution || desc.Height > GridSimulationMaxResolution)
        {
            return fail("の幅と高さはそれぞれ 8〜4096 にしてください。");
        }
        if (!std::isfinite(desc.CellSizeMeters) || desc.CellSizeMeters <= 0.0f)
        {
            return fail("の升目の大きさには有限の正の値を指定してください。");
        }
        if (desc.MaxInputs > GridSimulationMaxInputs)
        {
            return fail("の入力数の上限は 256 件までです。");
        }
        if (desc.Grids.empty() || desc.Grids.size() > GridSimulationMaxGridsPerDomain)
        {
            return fail("に登録する格子は 1〜16 個にしてください。");
        }
        if (desc.Stages.size() > GridSimulationMaxStagesPerDomain)
        {
            return fail("に登録できる段は 32 個までです。");
        }

        for (uint32_t i = 0; i < desc.Grids.size(); ++i)
        {
            const auto& grid = desc.Grids[i];
            if (!grid.Name.IsValid())
            {
                return fail("に名前のない格子があります。");
            }
            if (FindGridSimulationGrid(desc, grid.Name) != static_cast<int32_t>(i))
            {
                return fail("で格子" + QuotedName(grid.Name) + "の名前が重複しています。");
            }
            if (grid.Format > GridSimulationFormat::RGBA32F)
            {
                return fail("の格子" + QuotedName(grid.Name) + "の画像形式が不正です。");
            }
            if (grid.Dimension != GridSimulationDimension::Grid2D && grid.Dimension != GridSimulationDimension::Grid3D)
            {
                return fail("の格子" + QuotedName(grid.Name) + "の次元は 2 次元か 3 次元にしてください。");
            }
            if (grid.DownsampleShift > GridSimulationMaxDownsampleShift)
            {
                return fail("の格子" + QuotedName(grid.Name) + "の DownsampleShift は 3 以下にしてください。");
            }
            const uint32_t divisor = 1u << grid.DownsampleShift;
            if (desc.Width % divisor != 0 || desc.Height % divisor != 0)
            {
                return fail("の幅か高さが格子" + QuotedName(grid.Name) + "の縮小率の分母で割り切れません。");
            }
            if (desc.Width / divisor < GridSimulationMinResolution || desc.Height / divisor < GridSimulationMinResolution)
            {
                return fail("の格子" + QuotedName(grid.Name) + "は縮小後の幅か高さが 8 未満です。");
            }
            if (grid.Dimension == GridSimulationDimension::Grid3D)
            {
                if (desc.Depth % divisor != 0)
                {
                    return fail("の奥行きが格子" + QuotedName(grid.Name) + "の縮小率の分母で割り切れません。");
                }
                if (desc.Depth / divisor < GridSimulationMinResolution ||
                    desc.Width / divisor > GridSimulationMaxResolution3D ||
                    desc.Height / divisor > GridSimulationMaxResolution3D ||
                    desc.Depth / divisor > GridSimulationMaxResolution3D)
                {
                    return fail("の格子" + QuotedName(grid.Name) + "の縮小後の幅、高さ、奥行きはそれぞれ 8〜256 にしてください。");
                }
            }
            if (!AllFinite(grid.InitialValue))
            {
                return fail("の格子" + QuotedName(grid.Name) + "の初期値に有限でない値があります。");
            }
            if (!AllFinite(grid.BoundaryValue))
            {
                return fail("の格子" + QuotedName(grid.Name) + "の境界値に有限でない値があります。");
            }
        }
        if (desc.Depth != 1u && !GridSimulationHas3DGrid(desc))
        {
            return fail("には 3 次元の格子がないため、奥行きは 1 にしてください。");
        }
        for (uint32_t i = 0; i < desc.Stages.size(); ++i)
        {
            if (!ValidateStage(desc, i, outError))
            {
                return false;
            }
        }

        const uint32_t reset = GetGridSimulationResetDispatches(desc);
        const uint32_t move = GetGridSimulationMoveDispatches(desc);
        const uint32_t perStep = GetGridSimulationDispatchesPerStep(desc);
        // 初期化と、窓を移して 1 刻み進める処理は別のフレームで行う。
        const uint32_t required = std::max(reset, move + perStep);
        if (desc.MaxDispatchesPerFrame < required)
        {
            char reason[384];
            std::snprintf(reason, sizeof(reason),
                "の dispatch の上限は 1 フレーム %u 回ですが、最低 %u 回必要です。"
                "窓の初期化に %u 回、窓の移動に %u 回、段の実行に 1 刻みあたり %u 回かかります。",
                desc.MaxDispatchesPerFrame, required, reset, move, perStep);
            return fail(Container::String(reason) + (desc.MaxDispatchesPerFrame < std::max(reset, move) ?
                "MaxDispatchesPerFrame を増やしてください。" :
                "MaxDispatchesPerFrame を増やすか、段の繰り返し回数を減らしてください。"));
        }
        return true;
    }

    bool GridSimulationHas3DGrid(const GridSimulationDomainDesc& desc)
    {
        return std::any_of(desc.Grids.begin(), desc.Grids.end(), [](const auto& grid)
        {
            return grid.Dimension == GridSimulationDimension::Grid3D;
        });
    }

    bool GridSimulationGridHasTwoBuffers(const GridSimulationDomainDesc& desc, uint32_t gridIndex)
    {
        if (gridIndex >= desc.Grids.size())
        {
            return false;
        }
        const auto& grid = desc.Grids[gridIndex];
        if (desc.bWorldWindow || grid.bKeepPrevious)
        {
            return true;
        }
        for (const auto& stage : desc.Stages)
        {
            if (std::find(stage.Writes.begin(), stage.Writes.end(), grid.Name) == stage.Writes.end())
            {
                continue;
            }
            for (const auto& read : stage.Reads)
            {
                if (read.Grid == grid.Name)
                {
                    return true;
                }
            }
        }
        return false;
    }

    uint32_t GetGridSimulationDispatchesPerStep(const GridSimulationDomainDesc& desc)
    {
        uint32_t count = 0;
        for (const auto& stage : desc.Stages)
        {
            count += stage.Iterations;
        }
        return count;
    }

    uint32_t GetGridSimulationMoveDispatches(const GridSimulationDomainDesc& desc)
    {
        // 「前」と「今」のそれぞれを作業画像に写してから書き戻す。
        return desc.bWorldWindow ? static_cast<uint32_t>(desc.Grids.size()) * 4u : 0u;
    }

    uint32_t GetGridSimulationResetDispatches(const GridSimulationDomainDesc& desc)
    {
        uint32_t count = 0;
        for (uint32_t i = 0; i < desc.Grids.size(); ++i)
        {
            count += GridSimulationGridHasTwoBuffers(desc, i) ? 2u : 1u;
        }
        return count;
    }

    uint32_t GetGridSimulationGridWidth(const GridSimulationDomainDesc& desc, uint32_t gridIndex)
    {
        if (gridIndex >= desc.Grids.size() || desc.Grids[gridIndex].DownsampleShift > GridSimulationMaxDownsampleShift)
        {
            return 0;
        }
        return desc.Width >> desc.Grids[gridIndex].DownsampleShift;
    }

    uint32_t GetGridSimulationGridHeight(const GridSimulationDomainDesc& desc, uint32_t gridIndex)
    {
        if (gridIndex >= desc.Grids.size() || desc.Grids[gridIndex].DownsampleShift > GridSimulationMaxDownsampleShift)
        {
            return 0;
        }
        return desc.Height >> desc.Grids[gridIndex].DownsampleShift;
    }

    uint32_t GetGridSimulationGridDepth(const GridSimulationDomainDesc& desc, uint32_t gridIndex)
    {
        if (gridIndex >= desc.Grids.size() || desc.Grids[gridIndex].DownsampleShift > GridSimulationMaxDownsampleShift)
        {
            return 0;
        }
        const auto& grid = desc.Grids[gridIndex];
        return grid.Dimension == GridSimulationDimension::Grid3D ? desc.Depth >> grid.DownsampleShift : 1u;
    }

    uint32_t GetGridSimulationWorkGrid(const GridSimulationDomainDesc& desc, uint32_t gridIndex)
    {
        if (gridIndex >= desc.Grids.size())
        {
            return gridIndex;
        }
        const auto& grid = desc.Grids[gridIndex];
        for (uint32_t i = 0; i < gridIndex; ++i)
        {
            const auto& other = desc.Grids[i];
            if (other.Format == grid.Format && other.DownsampleShift == grid.DownsampleShift &&
                other.Dimension == grid.Dimension)
            {
                return i;
            }
        }
        return gridIndex;
    }

    uint64_t GetGridSimulationMemoryBytes(const GridSimulationDomainDesc& desc)
    {
        // GridSimulationFormat の順に、1 升のバイト数を並べる。
        constexpr uint64_t bytesPerCell[] = {2, 4, 8, 4, 16};
        static_assert(std::size(bytesPerCell) == static_cast<size_t>(GridSimulationFormat::RGBA32F) + 1u);
        uint64_t total = 0;
        for (uint32_t i = 0; i < desc.Grids.size(); ++i)
        {
            const uint64_t imageBytes = bytesPerCell[static_cast<size_t>(desc.Grids[i].Format)] *
                GetGridSimulationGridWidth(desc, i) * GetGridSimulationGridHeight(desc, i) * GetGridSimulationGridDepth(desc, i);
            total += imageBytes * (GridSimulationGridHasTwoBuffers(desc, i) ? 2u : 1u);
            if (desc.bWorldWindow && GetGridSimulationWorkGrid(desc, i) == i)
            {
                total += imageBytes;
            }
        }
        return total;
    }

    uint32_t GetGridSimulationSnapCells(const GridSimulationDomainDesc& desc)
    {
        uint32_t maxShift = 0;
        for (const auto& grid : desc.Grids)
        {
            maxShift = std::max(maxShift, grid.DownsampleShift);
        }
        return maxShift <= GridSimulationMaxDownsampleShift ? 1u << maxShift : 0u;
    }

    uint32_t GetGridSimulationSnapCellsY(const GridSimulationDomainDesc& desc)
    {
        uint32_t maxShift = 0;
        for (const auto& grid : desc.Grids)
        {
            if (grid.Dimension == GridSimulationDimension::Grid3D)
            {
                maxShift = std::max(maxShift, grid.DownsampleShift);
            }
        }
        return maxShift <= GridSimulationMaxDownsampleShift ? 1u << maxShift : 0u;
    }

    int32_t FindGridSimulationGrid(const GridSimulationDomainDesc& desc, Identity name)
    {
        for (size_t i = 0; i < desc.Grids.size(); ++i)
        {
            if (desc.Grids[i].Name == name)
            {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    int32_t FindGridSimulationStage(const GridSimulationDomainDesc& desc, Identity name)
    {
        for (size_t i = 0; i < desc.Stages.size(); ++i)
        {
            if (desc.Stages[i].Name == name)
            {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    GridSimulationSettings SanitizeGridSimulationSettings(const GridSimulationSettings& settings)
    {
        const GridSimulationSettings defaults;
        GridSimulationSettings result = settings;
        result.FixedStepSeconds = std::isfinite(settings.FixedStepSeconds)
            ? std::clamp(settings.FixedStepSeconds, 0.001f, 1.0f) : defaults.FixedStepSeconds;
        result.MaxStepsPerFrame = std::min(settings.MaxStepsPerFrame, GridSimulationMaxStepsPerFrame);
        result.TimeScale = std::isfinite(settings.TimeScale)
            ? std::clamp(settings.TimeScale, 0.0f, 8.0f) : defaults.TimeScale;
        for (float& param : result.Params)
        {
            if (!std::isfinite(param))
            {
                param = 0.0f;
            }
        }
        return result;
    }

    uint32_t SanitizeGridSimulationFrameInputs(Container::Span<const GridSimulationFrameInput> inputs,
        Container::VariableArray<GridSimulationFrameInput>& out)
    {
        // 先に各領域の最後の指定を選び、置き換えられる入力の配列はコピーしない。
        const GridSimulationFrameInput* selected[GridSimulationMaxDomains] = {};
        uint32_t count = 0;
        for (const auto& input : inputs)
        {
            if (!input.Domain.IsValid())
            {
                continue;
            }
            uint32_t index = 0;
            while (index < count && selected[index]->Domain != input.Domain)
            {
                ++index;
            }
            if (index < GridSimulationMaxDomains)
            {
                selected[index] = &input;
                count = std::max(count, index + 1u);
            }
        }

        // 入力が out 自身を参照している場合も、読み終えてから出力を置き換える。
        Container::VariableArray<GridSimulationFrameInput> sanitized(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& source = *selected[i];
            auto& target = sanitized[i];
            target.Domain = source.Domain;
            target.bOverrideSettings = source.bOverrideSettings;
            target.Settings = SanitizeGridSimulationSettings(source.Settings);
            target.bReset = source.bReset;
            if (std::isfinite(source.CenterXMeters) && std::isfinite(source.CenterZMeters) &&
                std::isfinite(source.CenterYMeters))
            {
                target.bHasCenter = source.bHasCenter;
                target.CenterXMeters = source.CenterXMeters;
                target.CenterZMeters = source.CenterZMeters;
                target.CenterYMeters = source.CenterYMeters;
            }
            target.Inputs.reserve(std::min<size_t>(source.Inputs.size(), GridSimulationMaxInputs));
            for (const auto& input : source.Inputs)
            {
                if (AllFinite(input.Data))
                {
                    target.Inputs.push_back(input);
                    if (target.Inputs.size() == GridSimulationMaxInputs)
                    {
                        break;
                    }
                }
            }
        }
        out = std::move(sanitized);
        return count;
    }

    GridSimulationClockResult AdvanceGridSimulationClock(double remainderSeconds, double deltaSeconds,
        const GridSimulationSettings& settings, uint32_t maxSteps)
    {
        const auto sanitized = SanitizeGridSimulationSettings(settings);
        const double step = sanitized.FixedStepSeconds;
        const double scale = sanitized.TimeScale;
        if (!std::isfinite(remainderSeconds) || remainderSeconds < 0.0)
        {
            remainderSeconds = 0.0;
        }
        if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0)
        {
            deltaSeconds = 0.0;
        }

        const double total = std::fma(deltaSeconds, scale, remainderSeconds);
        double wholeSteps;
        double remainder;
        if (total >= 0x1p32 * step)
        {
            // 回数は必ず上限を超える。倍率が最大の 8 でも積があふれないように時間を 8 で割る。
            wholeSteps = 0x1p32;
            const double part = deltaSeconds / 8.0;
            const double product = part * scale;
            // 積の丸めで落ちた桁にも刻みの端数が含まれるので、別々に余りを取ってから足す。
            const double error = std::fma(part, scale, -product);
            const double fraction = std::fmod(product, step / 8.0) + std::fmod(error, step / 8.0);
            remainder = std::fmod(fraction * 8.0 + std::fmod(remainderSeconds, step), step);
            if (remainder < 0.0)
            {
                remainder = std::min(remainder + step, std::nextafter(step, 0.0));
            }
        }
        else
        {
            // 商の切り捨ては整数の境目で 1 回ずれることがある。先に端数を除き、最も近い整数を採る。
            remainder = std::fmod(total, step);
            wholeSteps = std::round((total - remainder) / step);
            // 持ち越し時間に加算したときだけ、分割による境目の丸め誤差を補う。
            constexpr double tolerance = 16.0 * std::numeric_limits<double>::epsilon();
            if (remainderSeconds > 0.0 && deltaSeconds > 0.0 && scale > 0.0 && step - remainder <= tolerance * step)
            {
                remainder = 0.0;
                ++wholeSteps;
            }
        }

        GridSimulationClockResult result;
        result.bDroppedTime = wholeSteps > maxSteps;
        result.StepCount = result.bDroppedTime ? maxSteps : static_cast<uint32_t>(wholeSteps);
        result.RemainderSeconds = remainder;
        // 1 未満の値でも float への変換で 1 に丸まる場合がある。
        result.Alpha = std::min(static_cast<float>(remainder / step), std::nextafter(1.0f, 0.0f));
        return result;
    }

    namespace
    {
        bool SnapWindowAxis(double center, double cellSize, uint32_t extent, uint32_t snapCells, int64_t& origin)
        {
            const double cell = std::floor(center / cellSize);
            // INT64_MAX を double にすると 2^63 に丸まるため、上端を含めない。
            if (!std::isfinite(cell) || cell < -0x1p63 || cell >= 0x1p63)
            {
                return false;
            }
            const int64_t centerCell = static_cast<int64_t>(cell);
            const int64_t half = extent / 2;
            constexpr int64_t minimum = std::numeric_limits<int64_t>::min();
            if (centerCell < minimum + half)
            {
                return false;
            }
            const int64_t start = centerCell - half;
            // 負の余りを 0 以上に直して引くと、負の座標も小さい側の倍数にそろう。
            const int64_t excess = start % snapCells;
            const int64_t offset = excess < 0 ? excess + snapCells : excess;
            if (start < minimum + offset)
            {
                return false;
            }
            origin = start - offset;
            return true;
        }

        uint64_t CellDistance(int64_t a, int64_t b)
        {
            // 符号付きで大小を決めた後、差の全範囲を表せる符号なし整数で引く。
            return static_cast<uint64_t>(std::max(a, b)) - static_cast<uint64_t>(std::min(a, b));
        }
    } // 無名名前空間

    GridSimulationWindowResult CalculateGridSimulationWindow(const GridSimulationWindowOrigin& previous,
        double centerXMeters, double centerZMeters, double cellSizeMeters,
        uint32_t width, uint32_t height, uint32_t snapCells, uint32_t jumpCells,
        double centerYMeters, uint32_t depth, uint32_t snapCellsY)
    {
        GridSimulationWindowResult result;
        const bool bUseY = depth > 1u;
        if (!std::isfinite(cellSizeMeters) || cellSizeMeters <= 0.0 || width == 0 || height == 0 ||
            snapCells == 0 || (bUseY && snapCellsY == 0) ||
            !SnapWindowAxis(centerXMeters, cellSizeMeters, width, snapCells, result.Origin.X) ||
            !SnapWindowAxis(centerZMeters, cellSizeMeters, height, snapCells, result.Origin.Z) ||
            (bUseY && !SnapWindowAxis(centerYMeters, cellSizeMeters, depth, snapCellsY, result.Origin.Y)))
        {
            return {};
        }
        result.OriginXMeters = static_cast<double>(result.Origin.X) * cellSizeMeters;
        result.OriginZMeters = static_cast<double>(result.Origin.Z) * cellSizeMeters;
        result.OriginYMeters = static_cast<double>(result.Origin.Y) * cellSizeMeters;
        if (!std::isfinite(result.OriginXMeters) || !std::isfinite(result.OriginZMeters) || !std::isfinite(result.OriginYMeters))
        {
            return {};
        }
        result.Origin.bValid = true;
        const uint32_t limitX = jumpCells == 0 ? width : std::min(width, jumpCells);
        const uint32_t limitZ = jumpCells == 0 ? height : std::min(height, jumpCells);
        const uint32_t limitY = jumpCells == 0 ? depth : std::min(depth, jumpCells);
        if (previous.bValid && CellDistance(result.Origin.X, previous.X) < limitX &&
            CellDistance(result.Origin.Z, previous.Z) < limitZ &&
            (!bUseY || CellDistance(result.Origin.Y, previous.Y) < limitY))
        {
            result.bReset = false;
            result.ShiftX = result.Origin.X - previous.X;
            result.ShiftZ = result.Origin.Z - previous.Z;
            result.ShiftY = bUseY ? result.Origin.Y - previous.Y : 0;
        }
        return result;
    }
} // 名前空間 NorvesLib::Core::Rendering

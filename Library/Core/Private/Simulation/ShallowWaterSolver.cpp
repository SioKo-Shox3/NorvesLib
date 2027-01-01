/**
 * @file ShallowWaterSolver.cpp
 * @brief 浅水の格子と境界の入力を検査し、各升目の水深と流量から流速を求める。
 */

#include "Simulation/ShallowWaterSolver.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <utility>

namespace NorvesLib::Core::Simulation
{
    namespace
    {
        bool IsValidConfig(const ShallowWaterConfig& config) noexcept
        {
            return std::isfinite(config.CellSize) && config.CellSize > 0.0 &&
                   std::isfinite(config.Gravity) && config.Gravity > 0.0 &&
                   std::isfinite(config.ManningN) && config.ManningN >= 0.0 &&
                   std::isfinite(config.DryDepth) && config.DryDepth > 0.0 &&
                   std::isfinite(config.CflNumber) && config.CflNumber > 0.0 && config.CflNumber <= 1.0 &&
                   std::isfinite(config.MaxTimeStep) && config.MaxTimeStep > 0.0 &&
                   config.RowsPerBand > 0;
        }

        ShallowWaterResult ValidateGrid(const ShallowWaterGridView& values, size_t count) noexcept
        {
            const auto validSize = [count](const auto& field)
            {
                return field.empty() || (field.data() && field.size() == count);
            };
            if (!validSize(values.BedHeight) || !validSize(values.Depth) || !validSize(values.DischargeX) ||
                !validSize(values.DischargeZ) || !validSize(values.Obstacles))
            {
                return ShallowWaterResult::InvalidGridSize;
            }

            const auto finite = [](double value)
            {
                return std::isfinite(value);
            };
            if (!std::all_of(values.BedHeight.begin(), values.BedHeight.end(), finite))
            {
                return ShallowWaterResult::InvalidBedHeight;
            }
            for (double depth : values.Depth)
            {
                if (!std::isfinite(depth) || depth < 0.0)
                {
                    return ShallowWaterResult::InvalidDepth;
                }
            }
            if (!std::all_of(values.DischargeX.begin(), values.DischargeX.end(), finite) ||
                !std::all_of(values.DischargeZ.begin(), values.DischargeZ.end(), finite))
            {
                return ShallowWaterResult::InvalidDischarge;
            }
            return ShallowWaterResult::Success;
        }

        ShallowWaterResult ValidateBoundary(const ShallowWaterBoundary& boundary, size_t width, size_t height) noexcept
        {
            size_t length;
            switch (boundary.Edge)
            {
            case ShallowWaterEdge::MinX:
            case ShallowWaterEdge::MaxX:
                length = height;
                break;
            case ShallowWaterEdge::MinZ:
            case ShallowWaterEdge::MaxZ:
                length = width;
                break;
            default:
                return ShallowWaterResult::InvalidBoundary;
            }
            if (boundary.Begin >= boundary.End || boundary.End > length)
            {
                return ShallowWaterResult::InvalidBoundaryRange;
            }
            if (boundary.Type > ShallowWaterBoundaryType::LevelOutflow)
            {
                return ShallowWaterResult::InvalidBoundary;
            }
            if (!std::isfinite(boundary.Value) ||
                (boundary.Type == ShallowWaterBoundaryType::Inflow && boundary.Value < 0.0))
            {
                return ShallowWaterResult::InvalidBoundaryValue;
            }
            return ShallowWaterResult::Success;
        }
    } // namespace

    ShallowWaterResult ShallowWaterSolver::Initialize(size_t width, size_t height, const ShallowWaterConfig& config,
                                                     const ShallowWaterGridView& initial) noexcept
    {
        if (width == 0 || height == 0)
        {
            return ShallowWaterResult::InvalidDimensions;
        }
        // 升目の個数と、格子の全配列が占めるバイト数の両方が size_t に収まることを確かめる。
        constexpr size_t BytesPerCell = 4 * sizeof(double) + sizeof(uint8_t);
        if (width > SIZE_MAX / height || width * height > SIZE_MAX / BytesPerCell)
        {
            return ShallowWaterResult::CellCountOverflow;
        }
        if (!IsValidConfig(config))
        {
            return ShallowWaterResult::InvalidConfig;
        }
        const size_t count = width * height;
        const ShallowWaterResult result = ValidateGrid(initial, count);
        if (result != ShallowWaterResult::Success)
        {
            return result;
        }

        // 現在の格子を初期値として渡せるように、全ての値を写し終えてから入れ替える。
        try
        {
            Grid next;
            next.BedHeight.resize(count);
            next.Depth.resize(count);
            next.DischargeX.resize(count);
            next.DischargeZ.resize(count);
            next.Obstacles.resize(count);
            next.Apply(initial);
            m_Grid = std::move(next);
        }
        catch (const std::bad_alloc&)
        {
            return ShallowWaterResult::AllocationFailed;
        }
        m_Width = width;
        m_Height = height;
        m_Config = config;
        m_Boundaries.clear();
        return ShallowWaterResult::Success;
    }

    void ShallowWaterSolver::Grid::Apply(const ShallowWaterGridView& values) noexcept
    {
        if (values.BedHeight.empty() && values.Depth.empty() && values.DischargeX.empty() &&
            values.DischargeZ.empty() && values.Obstacles.empty())
        {
            return;
        }

        for (size_t i = 0; i < Depth.size(); ++i)
        {
            // 読み取り用の配列を別の項目の入力に使えるよう、同じ升目の値を先に全て読む。
            const double bed = values.BedHeight.empty() ? BedHeight[i] : values.BedHeight[i];
            const double depth = values.Depth.empty() ? Depth[i] : values.Depth[i];
            const double qx = values.DischargeX.empty() ? DischargeX[i] : values.DischargeX[i];
            const double qz = values.DischargeZ.empty() ? DischargeZ[i] : values.DischargeZ[i];
            const uint8_t obstacle = values.Obstacles.empty() ? Obstacles[i] : values.Obstacles[i];

            BedHeight[i] = bed;
            Depth[i] = obstacle ? 0.0 : depth;
            DischargeX[i] = obstacle ? 0.0 : qx;
            DischargeZ[i] = obstacle ? 0.0 : qz;
            Obstacles[i] = obstacle;
        }
    }

    ShallowWaterResult ShallowWaterSolver::SetGrid(const ShallowWaterGridView& values) noexcept
    {
        if (m_Grid.Depth.empty())
        {
            return ShallowWaterResult::NotInitialized;
        }
        const ShallowWaterResult result = ValidateGrid(values, m_Grid.Depth.size());
        if (result == ShallowWaterResult::Success)
        {
            m_Grid.Apply(values);
        }
        return result;
    }

    ShallowWaterGridView ShallowWaterSolver::GetGrid() const noexcept
    {
        return {m_Grid.BedHeight, m_Grid.Depth, m_Grid.DischargeX, m_Grid.DischargeZ, m_Grid.Obstacles};
    }

    ShallowWaterVelocity ShallowWaterSolver::GetVelocity(size_t x, size_t z) const noexcept
    {
        if (x >= m_Width || z >= m_Height)
        {
            return {};
        }
        const size_t index = z * m_Width + x;
        const double depth = m_Grid.Depth[index];
        if (depth < m_Config.DryDepth)
        {
            return {};
        }
        return {m_Grid.DischargeX[index] / depth, m_Grid.DischargeZ[index] / depth};
    }

    ShallowWaterResult ShallowWaterSolver::SetBoundaries(Container::Span<const ShallowWaterBoundary> boundaries) noexcept
    {
        if (m_Grid.Depth.empty())
        {
            return ShallowWaterResult::NotInitialized;
        }
        if (boundaries.empty())
        {
            m_Boundaries.clear();
            return ShallowWaterResult::Success;
        }
        if (!boundaries.data() || boundaries.size() > m_Boundaries.max_size())
        {
            return ShallowWaterResult::InvalidBoundary;
        }
        for (const auto& boundary : boundaries)
        {
            const ShallowWaterResult result = ValidateBoundary(boundary, m_Width, m_Height);
            if (result != ShallowWaterResult::Success)
            {
                return result;
            }
        }

        try
        {
            Container::VariableArray<ShallowWaterBoundary> sorted(boundaries.begin(), boundaries.end());
            std::sort(sorted.begin(), sorted.end(), [](const ShallowWaterBoundary& a, const ShallowWaterBoundary& b)
            {
                return a.Edge == b.Edge ? a.Begin < b.Begin : a.Edge < b.Edge;
            });

            // 同じ辺で開始位置の順に並べると、重なりは隣り合う区間だけで判定できる。
            for (size_t i = 1; i < sorted.size(); ++i)
            {
                if (sorted[i - 1].Edge == sorted[i].Edge && sorted[i - 1].End > sorted[i].Begin)
                {
                    return ShallowWaterResult::OverlappingBoundaries;
                }
            }
            m_Boundaries.swap(sorted);
        }
        catch (const std::bad_alloc&)
        {
            return ShallowWaterResult::AllocationFailed;
        }
        return ShallowWaterResult::Success;
    }
} // namespace NorvesLib::Core::Simulation

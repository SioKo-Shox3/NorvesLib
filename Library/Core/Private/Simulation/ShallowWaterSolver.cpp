/**
 * @file ShallowWaterSolver.cpp
 * @brief 静水の復元と HLL 流束を使い、浅水の格子を有限体積法で更新する。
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
                   std::isfinite(config.CflNumber) && config.CflNumber > 0.0 && config.CflNumber <= 0.25 &&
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

        double GridVolume(size_t width, double cellSize, Container::Span<const double> depth,
                          Container::Span<const uint8_t> obstacles) noexcept
        {
            // 初期化と部分更新でも、1 歩進めたときと同じ順で行ごとの体積を足す。
            double volume = 0.0;
            for (size_t begin = 0; begin < depth.size(); begin += width)
            {
                double rowDepth = 0.0;
                for (size_t i = begin; i < begin + width; ++i)
                {
                    if (obstacles.empty() || !obstacles[i])
                    {
                        rowDepth += depth[i];
                    }
                }
                volume += rowDepth * cellSize * cellSize;
            }
            return volume;
        }

        // 法線は常に +X または +Z を向き、接線はもう一方の軸の正方向を向く。
        struct FaceState
        {
            double Bed;
            double Depth;
            double Normal;
            double Tangent;
        };

        struct FaceFlux
        {
            double Mass;
            double NormalLeft;
            double NormalRight;
            double Tangent;
        };

        FaceState ReadState(const ShallowWaterSolver& solver, size_t x, size_t z, bool bAxisX) noexcept
        {
            const auto grid = solver.GetGrid();
            const size_t i = z * solver.GetWidth() + x;
            const auto velocity = solver.GetVelocity(x, z);
            return {grid.BedHeight[i], grid.Depth[i], bAxisX ? velocity.X : velocity.Z, bAxisX ? velocity.Z : velocity.X};
        }

        FaceState NeighborState(const ShallowWaterSolver& solver, size_t x, size_t z, bool bAxisX, bool bPositive,
                                FaceState own, bool& bWall) noexcept
        {
            size_t& coordinate = bAxisX ? x : z;
            const size_t extent = bAxisX ? solver.GetWidth() : solver.GetHeight();
            const bool bOutside = bPositive ? coordinate + 1 == extent : coordinate == 0;
            if (!bOutside)
            {
                coordinate = bPositive ? coordinate + 1 : coordinate - 1;
                if (!solver.GetGrid().Obstacles[z * solver.GetWidth() + x])
                {
                    bWall = false;
                    return ReadState(solver, x, z, bAxisX);
                }
            }

            // SetBoundaries で指定した流入・流出もここでは壁として扱い、次の単位で流入・流出の条件を適用する。
            bWall = true;
            own.Normal = -own.Normal;
            return own;
        }

        bool HllFlux(const FaceState& left, const FaceState& right, bool bWall,
                     const ShallowWaterConfig& config, FaceFlux& flux) noexcept
        {
            // Audusse ら（2004）の静水の復元。高い方の底より上にある水だけが面を通る。
            const double top = std::max(left.Bed, right.Bed);
            const double surfaceL = left.Bed + left.Depth;
            const double surfaceR = right.Bed + right.Depth;
            const double aboveL = surfaceL - top;
            const double aboveR = surfaceR - top;
            if (!std::isfinite(aboveL) || !std::isfinite(aboveR))
            {
                return false;
            }

            // 乾いた側に残る水は升目に保ち、面には出さない。丸めでも h* が元の h を超えないようにする。
            const double depthL = left.Depth < config.DryDepth ? 0.0 : left.Depth;
            const double depthR = right.Depth < config.DryDepth ? 0.0 : right.Depth;
            // 底をかさ上げしない側では、大きな標高を足して引く際の桁落ちを避ける。
            double hL = left.Bed == top ? depthL : std::clamp(aboveL, 0.0, depthL);
            double hR = right.Bed == top ? depthR : std::clamp(aboveR, 0.0, depthR);
            if (surfaceL == surfaceR)
            {
                // 水面が同じなら h* は浅い側の水深。側ごとに丸めの異なる上限を使うと静水が動いてしまう。
                hL = hR = std::min(depthL, depthR);
            }
            // 岸の底が水面以上なら両側の h* が 0。静水では反射面を含めて移流も圧力差もなく、
            // HLL の左右の流出量が等しい。積の丸め方によらず相殺後の値を直接返す。
            const bool bStill = hL == hR && left.Normal == 0.0 && right.Normal == 0.0 &&
                                left.Tangent == 0.0 && right.Tangent == 0.0;
            if ((hL == 0.0 && hR == 0.0) || bStill)
            {
                flux = {};
                return true;
            }

            const double uL = hL > 0.0 ? left.Normal : 0.0;
            const double uR = hR > 0.0 ? right.Normal : 0.0;
            const double ghL = config.Gravity * hL;
            const double ghR = config.Gravity * hR;
            const double cL = std::sqrt(ghL);
            const double cR = std::sqrt(ghR);
            // HLL の左右の波速を -b, a とする。乾いた側では u = c = 0、反射では法線速度の符号だけが変わる。
            // h* ≤ h なので、いずれの面でも a, b は更新前の全升目から求めた λ 以下。
            const double a = std::max({0.0, uL + cL, uR + cR});
            const double b = std::max({0.0, cL - uL, cR - uR});
            const double sum = a + b;
            if (!std::isfinite(sum) || sum <= 0.0)
            {
                return false;
            }

            // HLL の質量流束を左右からの流出量の差に展開する。-b ≤ uL,uR ≤ a なので両方の比は [0,1]。
            // 左からは hL·a、右からは hR·b までしか出ない。壁では反射した両側の流出が相殺する。
            const double fromL = hL * (a * ((b + uL) / sum));
            const double fromR = hR * (b * ((a - uR) / sum));
            flux.Mass = bWall ? 0.0 : fromL - fromR;
            flux.Tangent = bWall ? 0.0 : fromL * left.Tangent - fromR * right.Tangent;

            // 法線の流束は移流 + 自分の圧力 g·h²/2 + 相手の重み × 復元後の圧力差。
            // 自分の圧力は両面で共通なので差を取る前に消す。圧力差を hR - hL でくくると、
            // 底に段差があっても、静水では移流と補正の両方が厳密に 0 になる。
            const double advection = fromL * uL - fromR * uR;
            const double pressureDiff = (hR - hL) * (0.5 * ghL + 0.5 * ghR);
            flux.NormalLeft = advection + (b / sum) * pressureDiff;
            flux.NormalRight = advection - (a / sum) * pressureDiff;
            return std::isfinite(flux.Mass) && std::isfinite(flux.Tangent) &&
                   std::isfinite(flux.NormalLeft) && std::isfinite(flux.NormalRight);
        }

        bool ComputeFace(const ShallowWaterSolver& solver, size_t x, size_t z, ShallowWaterEdge edge, FaceFlux& flux) noexcept
        {
            const bool bAxisX = edge == ShallowWaterEdge::MinX || edge == ShallowWaterEdge::MaxX;
            const bool bPositive = edge == ShallowWaterEdge::MaxX || edge == ShallowWaterEdge::MaxZ;
            const FaceState own = ReadState(solver, x, z, bAxisX);
            bool bWall;
            const FaceState other = NeighborState(solver, x, z, bAxisX, bPositive, own, bWall);

            // どちらの升目からでも座標の小さい側を左にして同じ関数を呼ぶ。同じ質量流束を一方で引き、
            // もう一方で足す。外周と遮る物の面では厳密に 0 なので、丸めを除いて総水量は変わらない。
            return HllFlux(bPositive ? own : other, bPositive ? other : own, bWall, solver.GetConfig(), flux);
        }

        bool ApplyFriction(const ShallowWaterConfig& config, double timeStep, double depth, double& qx, double& qz) noexcept
        {
            if (depth < config.DryDepth)
            {
                qx = qz = 0.0;
                return true;
            }
            if (config.ManningN == 0.0 || (qx == 0.0 && qz == 0.0))
            {
                return true;
            }

            // |q| + k·|q|² = |q*| の正の解を有理化し、両成分に同じ倍率を掛けて向きを保つ。
            const double denominator = std::pow(depth, 7.0 / 3.0);
            if (!std::isfinite(denominator) || denominator == 0.0)
            {
                return false;
            }
            const double k = timeStep * config.Gravity * config.ManningN * config.ManningN / denominator;
            const double discriminant = 1.0 + 4.0 * k * std::hypot(qx, qz);
            if (!std::isfinite(discriminant))
            {
                return false;
            }
            const double scale = 2.0 / (1.0 + std::sqrt(discriminant));
            qx *= scale;
            qz *= scale;
            return true;
        }
    } // namespace

    ShallowWaterResult ShallowWaterSolver::Initialize(size_t width, size_t height, const ShallowWaterConfig& config,
                                                     const ShallowWaterGridView& initial) noexcept
    {
        if (width == 0 || height == 0)
        {
            return ShallowWaterResult::InvalidDimensions;
        }
        // 更新前後の格子と行ごとの集計を合わせたバイト数が size_t に収まることを確かめる。
        constexpr size_t BytesPerCell = 4 * sizeof(double) + sizeof(uint8_t) + sizeof(Cell);
        if (width > (SIZE_MAX - sizeof(RowStats)) / BytesPerCell ||
            height > SIZE_MAX / (width * BytesPerCell + sizeof(RowStats)))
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

        const double volume = GridVolume(width, config.CellSize, initial.Depth, initial.Obstacles);
        if (!std::isfinite(volume))
        {
            return ShallowWaterResult::NumericalFailure;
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
            Container::VariableArray<Cell> scratch(count);
            Container::VariableArray<RowStats> rows(height);
            next.Apply(initial);
            m_Grid = std::move(next);
            m_Next.swap(scratch);
            m_Rows.swap(rows);
        }
        catch (const std::bad_alloc&)
        {
            return ShallowWaterResult::AllocationFailed;
        }
        m_Width = width;
        m_Height = height;
        m_Config = config;
        m_ElapsedTime = 0.0;
        m_WaterVolume = volume;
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
        if (result != ShallowWaterResult::Success)
        {
            return result;
        }
        if (!values.Depth.empty() || !values.Obstacles.empty())
        {
            const auto grid = GetGrid();
            const double volume = GridVolume(m_Width, m_Config.CellSize,
                                             values.Depth.empty() ? grid.Depth : values.Depth,
                                             values.Obstacles.empty() ? grid.Obstacles : values.Obstacles);
            if (!std::isfinite(volume))
            {
                return ShallowWaterResult::NumericalFailure;
            }
            m_WaterVolume = volume;
        }
        m_Grid.Apply(values);
        return ShallowWaterResult::Success;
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

    bool ShallowWaterSolver::MeasureWaveSpeeds(size_t zBegin, size_t zEnd) noexcept
    {
        for (size_t z = zBegin; z < zEnd; ++z)
        {
            double maxSpeed = 0.0;
            for (size_t x = 0; x < m_Width; ++x)
            {
                const double depth = m_Grid.Depth[z * m_Width + x];
                // 乾いた升目の流速は 0 で、波速もどの濡れた升目より小さい。全て乾いていれば上限を使う。
                if (depth < m_Config.DryDepth)
                {
                    continue;
                }
                const auto velocity = GetVelocity(x, z);
                const double speed = std::max(std::abs(velocity.X), std::abs(velocity.Z)) +
                                     std::sqrt(m_Config.Gravity * depth);
                if (!std::isfinite(speed) || speed <= 0.0)
                {
                    return false;
                }
                maxSpeed = std::max(maxSpeed, speed);
            }
            m_Rows[z].MaxWaveSpeed = maxSpeed;
        }
        return true;
    }

    bool ShallowWaterSolver::UpdateRows(size_t zBegin, size_t zEnd, double timeStep) noexcept
    {
        const double ratio = timeStep / m_Config.CellSize;
        if (!std::isfinite(ratio))
        {
            return false;
        }
        for (size_t z = zBegin; z < zEnd; ++z)
        {
            double maxChange = 0.0;
            double rowDepth = 0.0;
            for (size_t x = 0; x < m_Width; ++x)
            {
                const size_t i = z * m_Width + x;
                Cell& next = m_Next[i];
                if (m_Grid.Obstacles[i])
                {
                    next = {};
                    continue;
                }

                // 4 面とも同じ更新前の格子を読み、この升目の更新後の値だけを書く。
                FaceFlux minX, maxX, minZ, maxZ;
                if (!ComputeFace(*this, x, z, ShallowWaterEdge::MinX, minX) ||
                    !ComputeFace(*this, x, z, ShallowWaterEdge::MaxX, maxX) ||
                    !ComputeFace(*this, x, z, ShallowWaterEdge::MinZ, minZ) ||
                    !ComputeFace(*this, x, z, ShallowWaterEdge::MaxZ, maxZ))
                {
                    return false;
                }

                // 各面の流出の上限は h*·λ ≤ h·λ。4·λ·Δt / CellSize ≤ 4·CflNumber ≤ 1 なので、
                // 全面から流出しても水深は負にならない。負値は切り上げず、計算の失敗として扱う。
                const double depth = m_Grid.Depth[i];
                next.Depth = depth + ratio * ((minX.Mass - maxX.Mass) + (minZ.Mass - maxZ.Mass));
                const bool bDry = depth < m_Config.DryDepth;
                next.DischargeX = (bDry ? 0.0 : m_Grid.DischargeX[i]) +
                    ratio * ((minX.NormalRight - maxX.NormalLeft) + (minZ.Tangent - maxZ.Tangent));
                next.DischargeZ = (bDry ? 0.0 : m_Grid.DischargeZ[i]) +
                    ratio * ((minZ.NormalRight - maxZ.NormalLeft) + (minX.Tangent - maxX.Tangent));
                if (!std::isfinite(next.Depth) || next.Depth < 0.0 ||
                    !std::isfinite(next.DischargeX) || !std::isfinite(next.DischargeZ) ||
                    !ApplyFriction(m_Config, timeStep, next.Depth, next.DischargeX, next.DischargeZ))
                {
                    return false;
                }
                maxChange = std::max(maxChange, std::abs(next.Depth - depth));
                rowDepth += next.Depth;
            }
            m_Rows[z].MaxDepthChange = maxChange;
            m_Rows[z].Volume = rowDepth * m_Config.CellSize * m_Config.CellSize;
        }
        return true;
    }

    ShallowWaterStepResult ShallowWaterSolver::Step(double maxTimeStep) noexcept
    {
        if (m_Grid.Depth.empty())
        {
            return {ShallowWaterResult::NotInitialized};
        }
        if (!std::isfinite(maxTimeStep) || maxTimeStep <= 0.0)
        {
            return {ShallowWaterResult::InvalidTimeStep};
        }
        if (!MeasureWaveSpeeds(0, m_Height))
        {
            return {ShallowWaterResult::NumericalFailure};
        }

        double lambda = 0.0;
        for (const auto& row : m_Rows)
        {
            lambda = std::max(lambda, row.MaxWaveSpeed);
        }
        double timeStep = std::min(m_Config.MaxTimeStep, maxTimeStep);
        if (lambda > 0.0)
        {
            const double cflStep = m_Config.CflNumber * m_Config.CellSize / lambda;
            if (!std::isfinite(cflStep) || cflStep <= 0.0)
            {
                return {ShallowWaterResult::NumericalFailure};
            }
            timeStep = std::min(timeStep, cflStep);
        }
        const double elapsed = m_ElapsedTime + timeStep;
        if (!std::isfinite(elapsed) || !UpdateRows(0, m_Height, timeStep))
        {
            return {ShallowWaterResult::NumericalFailure};
        }

        // 行の区切り方にかかわらず、行内は X の昇順、行の集計は Z の昇順で行う。
        double maxChange = 0.0;
        double volume = 0.0;
        for (const auto& row : m_Rows)
        {
            maxChange = std::max(maxChange, row.MaxDepthChange);
            volume += row.Volume;
        }
        const double rate = maxChange / timeStep;
        if (!std::isfinite(rate) || !std::isfinite(volume))
        {
            return {ShallowWaterResult::NumericalFailure};
        }

        // 全行の成功後に、貸し出した配列のアドレスを保って反映する。静水では 0 の符号も残す。
        for (size_t i = 0; i < m_Next.size(); ++i)
        {
            const Cell& next = m_Next[i];
            if (next.Depth != m_Grid.Depth[i])
            {
                m_Grid.Depth[i] = next.Depth;
            }
            if (next.DischargeX != m_Grid.DischargeX[i])
            {
                m_Grid.DischargeX[i] = next.DischargeX;
            }
            if (next.DischargeZ != m_Grid.DischargeZ[i])
            {
                m_Grid.DischargeZ[i] = next.DischargeZ;
            }
        }
        m_ElapsedTime = elapsed;
        m_WaterVolume = volume;
        return {ShallowWaterResult::Success, timeStep, rate, 0.0, 0.0};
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

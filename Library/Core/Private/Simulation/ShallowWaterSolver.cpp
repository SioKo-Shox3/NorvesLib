/**
 * @file ShallowWaterSolver.cpp
 * @brief 静水の復元と HLL 流束を使い、浅水の格子を有限体積法で更新する。
 */

#include "Simulation/ShallowWaterSolver.h"
#include "Thread/JobSystem.h"

#include <algorithm>
#include <cfloat>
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

        bool SameSurface(double surfaceL, double bedL, double depthL,
                         double surfaceR, double bedR, double depthR) noexcept
        {
            // S は両側の |底| と水深の最大値。ε = DBL_EPSILON とし、最近接丸めの相対誤差の上限を u = ε/2 とする。
            // 水位 η から底 b を引いて水深 h を求めるとき、|h - (η - b)| ≤ u·h/(1-u) ≤ εS。
            // b + h の丸め誤差も u·(|b| + h) ≤ εS なので、同じ水位から求め直した左右の水面の差は 4εS 以下。
            const double scale = std::max({std::abs(bedL), depthL, std::abs(bedR), depthR});
            return std::abs(surfaceL - surfaceR) <= 4.0 * DBL_EPSILON * scale;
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
            if (SameSurface(surfaceL, left.Bed, left.Depth, surfaceR, right.Bed, right.Depth))
            {
                // 水面が丸めの範囲で同じなら、浅い側にそろえて両側で h* ≤ h を保つ。
                // 隣り合う升目は同じ面の質量流束を逆の符号で使うので、水量も保たれる。
                hL = hR = std::min(depthL, depthR);
            }
            // 岸の底が水面以上なら両側の h* が 0。静水では壁、自由流出、湖と同じ水位の流出でも
            // 左右の h* が等しく、移流も圧力差もない。積の丸め方によらず相殺後の 0 を直接返す。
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
            // 自由流出は内外で同じ流速と水深を使う。λ には水位指定の面の外側と流入面の波速も含める。
            // h* ≤ h なので、HLL を使う各面の a, b は |u| + √(g·h) の最大値 λ 以下になる。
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

        bool IsXAxis(ShallowWaterEdge edge) noexcept
        {
            return edge == ShallowWaterEdge::MinX || edge == ShallowWaterEdge::MaxX;
        }

        bool IsPositiveEdge(ShallowWaterEdge edge) noexcept
        {
            return edge == ShallowWaterEdge::MaxX || edge == ShallowWaterEdge::MaxZ;
        }

        double InflowVelocity(double mass, double depth, double dryDepth) noexcept
        {
            return depth < dryDepth ? 0.0 : mass / depth;
        }

        bool InflowFlux(double inwardFlux, double depth, double dryDepth, bool bPositive, FaceFlux& flux) noexcept
        {
            // 最大座標の辺では流入は負の軸方向。流速も同じ向きなので、流束と流速の積は両端とも非負になる。
            // 壁と同じく自分の圧力は差を取る前に消えている。流量 0 なら全成分が 0 で静水を保つ。
            const double mass = bPositive ? -inwardFlux : inwardFlux;
            const double velocity = InflowVelocity(mass, depth, dryDepth);
            const double advection = mass * velocity;
            flux = {mass, advection, advection, 0.0};
            return std::isfinite(advection);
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
    }

    ShallowWaterResult ShallowWaterSolver::Initialize(size_t width, size_t height, const ShallowWaterConfig& config,
                                                     const ShallowWaterGridView& initial) noexcept
    {
        if (width == 0 || height == 0)
        {
            return ShallowWaterResult::InvalidDimensions;
        }
        // 1 行を 1 帯にした場合でも、格子、行の集計、帯の成否の合計バイト数が size_t に収まるようにする。
        constexpr size_t BytesPerCell = 4 * sizeof(double) + sizeof(uint8_t) + sizeof(Cell);
        constexpr size_t MaxRowOverhead = sizeof(RowStats) + sizeof(uint8_t);
        if (width > (SIZE_MAX - MaxRowOverhead) / BytesPerCell ||
            height > SIZE_MAX / (width * BytesPerCell + MaxRowOverhead))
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
            const size_t bandCount = 1 + (height - 1) / static_cast<size_t>(config.RowsPerBand);
            Container::VariableArray<uint8_t> bandSucceeded(bandCount);
            next.Apply(initial);
            m_Grid = std::move(next);
            m_Next.swap(scratch);
            m_Rows.swap(rows);
            m_BandSucceeded.swap(bandSucceeded);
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
        m_EdgeFaces = {};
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

    bool ShallowWaterSolver::PrepareBoundaries(double& maxWaveSpeed) noexcept
    {
        // 更新前の格子を使い、帯の分け方にかかわらず辺に沿った昇順で計算する。
        for (const auto& boundary : m_Boundaries)
        {
            const bool bAxisX = IsXAxis(boundary.Edge);
            const size_t extent = bAxisX ? m_Width : m_Height;
            const size_t fixed = IsPositiveEdge(boundary.Edge) ? extent - 1 : 0;
            const auto index = [this, bAxisX, fixed](size_t p)
            {
                return bAxisX ? p * m_Width + fixed : fixed * m_Width + p;
            };
            auto& faces = m_EdgeFaces[static_cast<size_t>(boundary.Edge)];
            if (boundary.Type == ShallowWaterBoundaryType::LevelOutflow)
            {
                for (size_t p = boundary.Begin; p < boundary.End; ++p)
                {
                    const size_t i = index(p);
                    if (m_Grid.Obstacles[i])
                    {
                        continue;
                    }
                    const double bed = m_Grid.BedHeight[i];
                    const double depth = m_Grid.Depth[i];
                    const double outside = std::max(0.0, boundary.Value - bed);
                    const auto velocity = GetVelocity(bAxisX ? fixed : p, bAxisX ? p : fixed);
                    // 指定水位と内側の水面が丸めの範囲で等しい静水なら、HLL の両側に同じ水深を渡す。
                    const bool bStill = velocity.X == 0.0 && velocity.Z == 0.0 &&
                                        SameSurface(bed + depth, bed, depth, boundary.Value, bed, outside);
                    faces[p].OutsideDepth = bStill ? depth : outside;

                    // 内側が乾いていても外から波が来る。λ には内側に加えて指定水位から求めた波速も含める。
                    const double normal = bAxisX ? velocity.X : velocity.Z;
                    const double speed = std::abs(normal) + std::sqrt(m_Config.Gravity * outside);
                    if (!std::isfinite(speed))
                    {
                        return false;
                    }
                    maxWaveSpeed = std::max(maxWaveSpeed, speed);
                }
                continue;
            }
            if (boundary.Type != ShallowWaterBoundaryType::Inflow || boundary.Value == 0.0)
            {
                continue;
            }

            // まず各面にマニングの重み h^(5/3) を置き、区間の合計が決まってから流束に置き換える。
            // 重みの合計が 0 なら、遮る物がない升目に等分する。全て塞がっていれば流入は 0 のまま。
            double sum = 0.0;
            size_t openCount = 0;
            for (size_t p = boundary.Begin; p < boundary.End; ++p)
            {
                const size_t i = index(p);
                faces[p].InflowFlux = 0.0;
                if (!m_Grid.Obstacles[i])
                {
                    ++openCount;
                    const double depth = m_Grid.Depth[i];
                    if (depth >= m_Config.DryDepth)
                    {
                        faces[p].InflowFlux = std::pow(depth, 5.0 / 3.0);
                        sum += faces[p].InflowFlux;
                    }
                }
            }
            if (!std::isfinite(sum))
            {
                return false;
            }
            if (openCount == 0)
            {
                continue;
            }
            for (size_t p = boundary.Begin; p < boundary.End; ++p)
            {
                const size_t i = index(p);
                if (m_Grid.Obstacles[i])
                {
                    continue;
                }
                const double share = sum > 0.0 ? faces[p].InflowFlux / sum : 1.0 / static_cast<double>(openCount);
                faces[p].InflowFlux = boundary.Value * share / m_Config.CellSize;
                if (!std::isfinite(faces[p].InflowFlux))
                {
                    return false;
                }

                // 流入の速さは升目の流速と異なる。乾いた升目では流速も復元水深も 0 とする。
                const double depth = m_Grid.Depth[i];
                const double velocity = InflowVelocity(faces[p].InflowFlux, depth, m_Config.DryDepth);
                if (velocity == 0.0)
                {
                    // 水がある場合の重力波は升目の波速に含まれる。
                    continue;
                }
                const double speed = std::abs(velocity) + std::sqrt(m_Config.Gravity * depth);
                if (!std::isfinite(speed))
                {
                    return false;
                }
                maxWaveSpeed = std::max(maxWaveSpeed, speed);
            }
        }
        return true;
    }

    bool ShallowWaterSolver::MeasureWaveSpeeds(size_t zBegin, size_t zEnd) noexcept
    {
        for (size_t z = zBegin; z < zEnd; ++z)
        {
            double maxSpeed = 0.0;
            for (size_t x = 0; x < m_Width; ++x)
            {
                const double depth = m_Grid.Depth[z * m_Width + x];
                // 乾いた升目は復元水深と流速がともに 0。流入面と水位を指定した面の波速は境界の準備で調べる。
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
        const auto computeFace = [this](size_t x, size_t z, ShallowWaterEdge edge, FaceFlux& flux)
        {
            const bool bAxisX = IsXAxis(edge);
            const bool bPositive = IsPositiveEdge(edge);
            const FaceState own = ReadState(*this, x, z, bAxisX);
            const auto solve = [&](const FaceState& other, bool bWall)
            {
                // 内部の面はどちらの升目からも座標の小さい側を左にする。
                // 同じ質量流束を一方で足し、もう一方で引くので、丸めを除き内部では水量が変わらない。
                return HllFlux(bPositive ? own : other, bPositive ? other : own, bWall, m_Config, flux);
            };

            size_t& coordinate = bAxisX ? x : z;
            const size_t extent = bAxisX ? m_Width : m_Height;
            const bool bOutside = bPositive ? coordinate + 1 == extent : coordinate == 0;
            if (!bOutside)
            {
                coordinate = bPositive ? coordinate + 1 : coordinate - 1;
                if (!m_Grid.Obstacles[z * m_Width + x])
                {
                    return solve(ReadState(*this, x, z, bAxisX), false);
                }
            }
            else
            {
                const auto& faces = m_EdgeFaces[static_cast<size_t>(edge)];
                const BoundaryFace face = faces.empty() ? BoundaryFace{} : faces[bAxisX ? z : x];
                if (face.Type == ShallowWaterBoundaryType::Inflow)
                {
                    return InflowFlux(face.InflowFlux, own.Depth, m_Config.DryDepth, bPositive, flux);
                }
                if (face.Type == ShallowWaterBoundaryType::LevelOutflow)
                {
                    FaceState outside = own;
                    outside.Depth = face.OutsideDepth;
                    return solve(outside, false);
                }
                if (face.Type == ShallowWaterBoundaryType::FreeOutflow)
                {
                    if (!solve(own, false))
                    {
                        return false;
                    }
                    if (bPositive ? flux.Mass >= 0.0 : flux.Mass <= 0.0)
                    {
                        return true;
                    }
                }
            }

            // 壁、遮る物、自由流出での逆流は法線速度だけを反転し、質量流束を厳密に 0 にする。
            FaceState reflected = own;
            reflected.Normal = -own.Normal;
            return solve(reflected, true);
        };

        const double ratio = timeStep / m_Config.CellSize;
        if (!std::isfinite(ratio))
        {
            return false;
        }
        for (size_t z = zBegin; z < zEnd; ++z)
        {
            double maxChange = 0.0;
            double rowDepth = 0.0;
            double inflow = 0.0;
            double outflow = 0.0;
            const auto addVolume = [&](double inwardFlux)
            {
                const double volume = inwardFlux * m_Config.CellSize * timeStep;
                if (volume > 0.0)
                {
                    inflow += volume;
                }
                else
                {
                    outflow -= volume;
                }
            };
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
                if (!computeFace(x, z, ShallowWaterEdge::MinX, minX) ||
                    !computeFace(x, z, ShallowWaterEdge::MaxX, maxX) ||
                    !computeFace(x, z, ShallowWaterEdge::MinZ, minZ) ||
                    !computeFace(x, z, ShallowWaterEdge::MaxZ, maxZ))
                {
                    return false;
                }

                // 外周で水深の更新に使う質量流束そのものを内向き正で数える。角では各面を別々に足す。
                // 流束 × 面の幅 × Δt が出入りした体積で、総水量の変化は流入量から流出量を引いた値になる。
                if (x == 0)
                {
                    addVolume(minX.Mass);
                }
                if (x + 1 == m_Width)
                {
                    addVolume(-maxX.Mass);
                }
                if (z == 0)
                {
                    addVolume(minZ.Mass);
                }
                if (z + 1 == m_Height)
                {
                    addVolume(-maxZ.Mass);
                }

                // λ は升目、水位指定の面の外側、流量を配った流入面の |u| + √(g·h) の最大値。
                // 流入面は水を足すだけで、内部の面と 2 種類の流出面の外向き流束は最大でも h*·λ ≤ h·λ。
                // 4·λ·Δt / CellSize ≤ 4·CflNumber ≤ 1 なので、4 面から出ても水深は負にならない。
                // 丸めで負になった場合も切り上げず、計算の失敗として扱う。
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
            m_Rows[z].InflowVolume = inflow;
            m_Rows[z].OutflowVolume = outflow;
        }
        return true;
    }

    void ShallowWaterSolver::SwapRows(size_t zBegin, size_t zEnd) noexcept
    {
        // 貸し出した配列のアドレスを保ち、元の値を作業配列に残す。等しい値は触らず、0 の符号も保つ。
        const size_t end = zEnd * m_Width;
        for (size_t i = zBegin * m_Width; i < end; ++i)
        {
            Cell& next = m_Next[i];
            if (next.Depth != m_Grid.Depth[i])
            {
                std::swap(m_Grid.Depth[i], next.Depth);
            }
            if (next.DischargeX != m_Grid.DischargeX[i])
            {
                std::swap(m_Grid.DischargeX[i], next.DischargeX);
            }
            if (next.DischargeZ != m_Grid.DischargeZ[i])
            {
                std::swap(m_Grid.DischargeZ[i], next.DischargeZ);
            }
        }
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
        double lambda = 0.0;
        if (!PrepareBoundaries(lambda))
        {
            return {ShallowWaterResult::NumericalFailure};
        }

        // 各升目は更新前の格子だけから決まり、共有する面の流束は両側で同じ関数に同じ順で引数を渡して求める。
        // 集計は帯をまたいで行の昇順に固定するので、スレッド数や帯の行数が変わっても丸めの順は変わらない。
        const auto runBand = [this](size_t band, const auto& processRows) noexcept
        {
            const size_t rows = static_cast<size_t>(m_Config.RowsPerBand);
            const size_t begin = band * rows;
            return processRows(begin, begin + std::min(rows, m_Height - begin));
        };
        const auto forBands = [&](const auto& processRows) noexcept
        {
            const size_t bandCount = m_BandSucceeded.size();
            const auto run = [&](size_t band) noexcept
            {
                m_BandSucceeded[band] = runBand(band, processRows);
            };
            if (m_Config.Jobs)
            {
                try
                {
                    m_Config.Jobs->ParallelFor(bandCount, 1, run);
                }
                catch (const std::bad_alloc&)
                {
                    return ShallowWaterResult::AllocationFailed;
                }
                catch (...)
                {
                    return ShallowWaterResult::NumericalFailure;
                }
            }
            else
            {
                for (size_t band = 0; band < bandCount; ++band)
                {
                    run(band);
                }
            }
            for (uint8_t bSucceeded : m_BandSucceeded)
            {
                if (!bSucceeded)
                {
                    return ShallowWaterResult::NumericalFailure;
                }
            }
            return ShallowWaterResult::Success;
        };

        auto result = forBands([this](size_t begin, size_t end) noexcept
        {
            return MeasureWaveSpeeds(begin, end);
        });
        if (result != ShallowWaterResult::Success)
        {
            return {result};
        }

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
        if (!std::isfinite(elapsed))
        {
            return {ShallowWaterResult::NumericalFailure};
        }
        result = forBands([this, timeStep](size_t begin, size_t end) noexcept
        {
            return UpdateRows(begin, end, timeStep);
        });
        if (result != ShallowWaterResult::Success)
        {
            return {result};
        }

        // 行の区切り方にかかわらず、行内は X の昇順、行の集計は Z の昇順で行う。
        double maxChange = 0.0;
        double volume = 0.0;
        double inflow = 0.0;
        double outflow = 0.0;
        for (const auto& row : m_Rows)
        {
            maxChange = std::max(maxChange, row.MaxDepthChange);
            volume += row.Volume;
            inflow += row.InflowVolume;
            outflow += row.OutflowVolume;
        }
        const double rate = maxChange / timeStep;
        if (!std::isfinite(rate) || !std::isfinite(volume) ||
            !std::isfinite(inflow) || !std::isfinite(outflow))
        {
            return {ShallowWaterResult::NumericalFailure};
        }

        // ジョブの登録中に先の帯が反映を終えることがある。今回反映した帯だけを元に戻せるようにする。
        std::fill(m_BandSucceeded.begin(), m_BandSucceeded.end(), 0);
        const auto swapRows = [this](size_t begin, size_t end) noexcept
        {
            SwapRows(begin, end);
            return true;
        };
        result = forBands(swapRows);
        if (result != ShallowWaterResult::Success)
        {
            for (size_t band = 0; band < m_BandSucceeded.size(); ++band)
            {
                if (m_BandSucceeded[band])
                {
                    runBand(band, swapRows);
                }
            }
            return {result};
        }
        m_ElapsedTime = elapsed;
        m_WaterVolume = volume;
        return {ShallowWaterResult::Success, timeStep, rate, inflow, outflow};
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
            m_EdgeFaces = {};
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
            // 区間を面ごとの表に展開する。空の辺と区間のすき間は壁のままにする。
            EdgeTable table;
            for (const auto& boundary : sorted)
            {
                auto& faces = table[static_cast<size_t>(boundary.Edge)];
                if (faces.empty())
                {
                    faces.resize(IsXAxis(boundary.Edge) ? m_Height : m_Width);
                }
                for (size_t p = boundary.Begin; p < boundary.End; ++p)
                {
                    faces[p].Type = boundary.Type;
                }
            }
            m_Boundaries.swap(sorted);
            m_EdgeFaces = std::move(table);
        }
        catch (const std::bad_alloc&)
        {
            return ShallowWaterResult::AllocationFailed;
        }
        return ShallowWaterResult::Success;
    }
}

/**
 * @file LiquidSolver.cpp
 * @brief 液体の計算を初期化し、遮る物と源の入力を検査して保持する。
 */

#include "Simulation/LiquidSolver.h"
#include "Simulation/LiquidSolverState.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <new>
#include <numeric>
#include <utility>

namespace NorvesLib::Core::Simulation
{
    namespace
    {
        using LiquidDetail::LiquidCellType;
        using LiquidDetail::LiquidGrid;
        using LiquidDetail::LiquidParallel;
        using LiquidDetail::LiquidSolverState;

        bool IsFinite(const LiquidVector3& value) noexcept
        {
            return std::isfinite(value.X) && std::isfinite(value.Y) && std::isfinite(value.Z);
        }

        bool IsPositive(double value) noexcept
        {
            return std::isfinite(value) && value > 0.0;
        }

        LiquidResult PrepareConfig(LiquidSolverConfig& config, const LiquidGrid& grid) noexcept
        {
            const size_t nx = config.CellCountX;
            const size_t ny = config.CellCountY;
            const size_t nz = config.CellCountZ;
            if (nx == 0 || ny == 0 || nz == 0)
            {
                return LiquidResult::InvalidDimensions;
            }
            // 節点の数が収まれば、各方向の面と升目の数も収まる。加算の前に各軸も調べる。
            const size_t limit = (std::min)(grid.SolidDistance.max_size(), static_cast<size_t>(UINT32_MAX));
            if (nx >= limit || ny >= limit || nz >= limit || nx + 1 > limit / (ny + 1) / (nz + 1))
            {
                return LiquidResult::CellCountOverflow;
            }

            const uint32_t axis = config.ParticlesPerCellAxis;
            if (!IsPositive(config.CellSize) || !IsFinite(config.Origin) || !IsFinite(config.Gravity) ||
                !IsPositive(config.CflNumber) || config.CflNumber > 5.0 ||
                !IsPositive(config.MinTimeStep) || !IsPositive(config.MaxTimeStep) || config.MinTimeStep > config.MaxTimeStep ||
                axis == 0 || axis > 4 || config.MaxParticleCount == 0 || config.MaxParticleCount > UINT32_MAX)
            {
                return LiquidResult::InvalidConfig;
            }
            // 初期の相対残差は 1 なので、許容値が 1 以上だと圧力の反復が始まらない。
            if (!IsPositive(config.PressureTolerance) || config.PressureTolerance >= 1.0 || config.PressureMaxIterations == 0 ||
                !IsPositive(config.PreconditionerTau) || config.PreconditionerTau > 1.0 ||
                !IsPositive(config.PreconditionerSigma) || config.PreconditionerSigma > 1.0)
            {
                return LiquidResult::InvalidConfig;
            }
            // 最も遠い節点でも、距離の関数に有限の座標を渡せるようにする。
            if (!std::isfinite(config.Origin.X + config.CellSize * static_cast<double>(nx)) ||
                !std::isfinite(config.Origin.Y + config.CellSize * static_cast<double>(ny)) ||
                !std::isfinite(config.Origin.Z + config.CellSize * static_cast<double>(nz)))
            {
                return LiquidResult::InvalidConfig;
            }
            for (LiquidBoundaryType boundary : config.Boundaries)
            {
                if (boundary > LiquidBoundaryType::Open)
                {
                    return LiquidResult::InvalidConfig;
                }
            }

            const uint32_t target = axis * axis * axis;
            if (config.MinParticlesPerCell == 0)
            {
                config.MinParticlesPerCell = (3 * target + 7) / 8;
            }
            if (config.MaxParticlesPerCell == 0)
            {
                config.MaxParticlesPerCell = 2 * target;
            }
            if (config.MinParticlesPerCell > target || config.MaxParticlesPerCell < target)
            {
                return LiquidResult::InvalidConfig;
            }
            if (config.ExtrapolationLayers == 0)
            {
                config.ExtrapolationLayers = static_cast<uint32_t>(std::ceil(config.CflNumber)) + 2;
            }
            config.BandSize = LiquidParallel{config.Jobs, config.BandSize}.GetBandSize();
            return LiquidResult::Success;
        }

        // 符号が異なる辺で、始点から距離 0 の交点までの割合。両端の絶対値の和があふれない形で求める。
        double EdgeFraction(double from, double to) noexcept
        {
            const double a = std::abs(from);
            const double b = std::abs(to);
            if (a > b)
            {
                return 1.0 / (1.0 + b / a);
            }
            const double ratio = a / b;
            return ratio / (1.0 + ratio);
        }

        double CornerArea(double corner, double left, double right) noexcept
        {
            return 0.5 * EdgeFraction(corner, left) * EdgeFraction(corner, right);
        }

        double FaceCenter(double a, double b, double c, double d) noexcept
        {
            return std::midpoint(std::midpoint(a, c), std::midpoint(b, d));
        }

        // 面を周回する順に 4 隅を渡す。Bridson の方法で辺の交点を結び、正の側の面積を求める。
        double CutFaceArea(double a, double b, double c, double d) noexcept
        {
            if (a <= 0.0 && b <= 0.0 && c <= 0.0 && d <= 0.0)
            {
                return 0.0;
            }
            if (a > 0.0 && b > 0.0 && c > 0.0 && d > 0.0)
            {
                return 1.0;
            }
            // 正の隅と 0 以下の隅が両方あるので、回転すれば必ず d から a の辺で正に変わる。
            while (a <= 0.0 || d > 0.0)
            {
                const double first = a;
                a = b;
                b = c;
                c = d;
                d = first;
            }
            if (b > 0.0)
            {
                if (c > 0.0)
                {
                    return 1.0 - CornerArea(d, a, c);
                }
                return 0.5 * (EdgeFraction(a, d) + EdgeFraction(b, c));
            }
            if (c <= 0.0)
            {
                return CornerArea(a, b, d);
            }
            // 正の隅が対角にあるときだけ、中心の符号でどちらの側をつなぐか決める。
            if (FaceCenter(a, b, c, d) > 0.0)
            {
                return 1.0 - (CornerArea(b, a, c) + CornerArea(d, a, c));
            }
            return CornerArea(a, b, d) + CornerArea(c, b, d);
        }

        double OpenFraction(bool bWall, double a, double b, double c, double d) noexcept
        {
            if (bWall)
            {
                return 0.0;
            }
            const double area = CutFaceArea(a, b, c, d);
            constexpr double MinFraction = 0.01; // 圧力の行列に極端に小さな係数を残さないための仮のしきい値。
            if (area < MinFraction)
            {
                return 0.0;
            }
            return area > 1.0 - MinFraction ? 1.0 : area;
        }

        bool SampleObstacles(const LiquidGrid& grid, Container::Span<const LiquidObstacle> obstacles,
                             const LiquidParallel& parallel, Container::Span<double> distances)
        {
            Thread::Atomic<bool> bInvalid{false};
            ForEachLiquidBand(parallel, distances.size(), [&](size_t, size_t begin, size_t end)
            {
                for (size_t node = begin; node < end; ++node)
                {
                    const size_t row = node / (grid.NX + 1);
                    const LiquidVector3 position{
                        grid.Origin.X + grid.CellSize * static_cast<double>(node % (grid.NX + 1)),
                        grid.Origin.Y + grid.CellSize * static_cast<double>(row % (grid.NY + 1)),
                        grid.Origin.Z + grid.CellSize * static_cast<double>(row / (grid.NY + 1))};
                    double nearest = (std::numeric_limits<double>::max)();
                    for (const auto& obstacle : obstacles)
                    {
                        const double distance = obstacle.Distance(obstacle.Context, position);
                        if (!std::isfinite(distance))
                        {
                            bInvalid.Store(true);
                            return;
                        }
                        nearest = (std::min)(nearest, distance);
                    }
                    distances[node] = nearest;
                }
            });
            return !bInvalid.Load();
        }

        void UpdateObstacleGeometry(LiquidGrid& grid) noexcept
        {
            const auto wall = [&](LiquidFace face)
            {
                return grid.Boundaries[static_cast<size_t>(face)] == LiquidBoundaryType::Wall;
            };
            const auto& distance = grid.SolidDistance;
            for (size_t k = 0; k < grid.NZ; ++k)
            {
                for (size_t j = 0; j < grid.NY; ++j)
                {
                    for (size_t i = 0; i < grid.NX; ++i)
                    {
                        const double d000 = distance[grid.NodeIndex(i, j, k)];
                        const double d100 = distance[grid.NodeIndex(i + 1, j, k)];
                        const double d010 = distance[grid.NodeIndex(i, j + 1, k)];
                        const double d110 = distance[grid.NodeIndex(i + 1, j + 1, k)];
                        const double d001 = distance[grid.NodeIndex(i, j, k + 1)];
                        const double d101 = distance[grid.NodeIndex(i + 1, j, k + 1)];
                        const double d011 = distance[grid.NodeIndex(i, j + 1, k + 1)];
                        const double d111 = distance[grid.NodeIndex(i + 1, j + 1, k + 1)];

                        // 負方向の面は手前の升目で計算済みなので、領域の端だけ補う。
                        const size_t u = grid.UIndex(i, j, k);
                        const size_t v = grid.VIndex(i, j, k);
                        const size_t w = grid.WIndex(i, j, k);
                        if (i == 0)
                        {
                            grid.OpenU[u] = OpenFraction(wall(LiquidFace::MinX), d000, d010, d011, d001);
                        }
                        if (j == 0)
                        {
                            grid.OpenV[v] = OpenFraction(wall(LiquidFace::MinY), d000, d100, d101, d001);
                        }
                        if (k == 0)
                        {
                            grid.OpenW[w] = OpenFraction(wall(LiquidFace::MinZ), d000, d100, d110, d010);
                        }
                        const size_t nextU = grid.UIndex(i + 1, j, k);
                        const size_t nextV = grid.VIndex(i, j + 1, k);
                        const size_t nextW = grid.WIndex(i, j, k + 1);
                        grid.OpenU[nextU] = OpenFraction(i + 1 == grid.NX && wall(LiquidFace::MaxX), d100, d110, d111, d101);
                        grid.OpenV[nextV] = OpenFraction(j + 1 == grid.NY && wall(LiquidFace::MaxY), d010, d110, d111, d011);
                        grid.OpenW[nextW] = OpenFraction(k + 1 == grid.NZ && wall(LiquidFace::MaxZ), d001, d101, d111, d011);

                        const bool bClosed = grid.OpenU[u] == 0.0 && grid.OpenU[nextU] == 0.0 &&
                                             grid.OpenV[v] == 0.0 && grid.OpenV[nextV] == 0.0 &&
                                             grid.OpenW[w] == 0.0 && grid.OpenW[nextW] == 0.0;
                        const double center = std::midpoint(FaceCenter(d000, d100, d110, d010),
                                                            FaceCenter(d001, d101, d111, d011));
                        grid.CellType[grid.CellIndex(i, j, k)] = bClosed || center <= 0.0 ? LiquidCellType::Solid
                                                                                       : LiquidCellType::Air;
                    }
                }
            }
        }

        bool IsValidSource(const LiquidSource& source) noexcept
        {
            const auto& direction = source.Direction;
            return source.Shape <= LiquidSourceShape::Box && source.Mode <= LiquidSourceMode::Once &&
                   IsFinite(source.Center) && IsPositive(source.Radius) && IsPositive(source.HalfExtents.X) &&
                   IsPositive(source.HalfExtents.Y) && IsPositive(source.HalfExtents.Z) && IsFinite(source.Up) &&
                   IsFinite(direction) && (direction.X != 0.0 || direction.Y != 0.0 || direction.Z != 0.0) &&
                   std::isfinite(source.Speed) && source.Speed >= 0.0 &&
                   std::isfinite(source.StartTime) && std::isfinite(source.EndTime) &&
                   (source.Mode == LiquidSourceMode::Once || source.EndTime >= source.StartTime);
        }

        LiquidVector3 NormalizeDirection(const LiquidVector3& direction) noexcept
        {
            // 極端に大きい値でも小さい値でも、長さを求める前に最大成分の絶対値を 1 にそろえる。
            const double scale = (std::max)({std::abs(direction.X), std::abs(direction.Y), std::abs(direction.Z)});
            const double x = direction.X / scale;
            const double y = direction.Y / scale;
            const double z = direction.Z / scale;
            const double length = std::sqrt(x * x + y * y + z * z);
            return {x / length, y / length, z / length};
        }

        void HashWord(uint64_t& hash, uint64_t word) noexcept
        {
            // FNV-1a の 64 ビット版。機種によらず下位バイトから順に取り込む。
            constexpr uint64_t FnvPrime = 1099511628211ULL;
            for (size_t i = 0; i < sizeof(word); ++i)
            {
                hash ^= static_cast<uint8_t>(word);
                hash *= FnvPrime;
                word >>= 8;
            }
        }

        void HashVector(uint64_t& hash, const LiquidVector3& value) noexcept
        {
            HashWord(hash, std::bit_cast<uint64_t>(value.X));
            HashWord(hash, std::bit_cast<uint64_t>(value.Y));
            HashWord(hash, std::bit_cast<uint64_t>(value.Z));
        }
    }

    const char* GetLiquidResultName(LiquidResult result) noexcept
    {
        switch (result)
        {
        case LiquidResult::Success: return "Success";
        case LiquidResult::NotInitialized: return "NotInitialized";
        case LiquidResult::InvalidConfig: return "InvalidConfig";
        case LiquidResult::InvalidDimensions: return "InvalidDimensions";
        case LiquidResult::CellCountOverflow: return "CellCountOverflow";
        case LiquidResult::InvalidSource: return "InvalidSource";
        case LiquidResult::InvalidObstacle: return "InvalidObstacle";
        case LiquidResult::InvalidTimeStep: return "InvalidTimeStep";
        case LiquidResult::AllocationFailed: return "AllocationFailed";
        case LiquidResult::NumericalFailure: return "NumericalFailure";
        }
        return "Unknown";
    }

    LiquidSolver::LiquidSolver() noexcept
        : m_State(new (std::nothrow) LiquidSolverState)
    {
    }

    LiquidSolver::~LiquidSolver()
    {
        delete m_State;
    }

    LiquidResult LiquidSolver::Initialize(const LiquidSolverConfig& config)
    {
        if (!m_State)
        {
            return LiquidResult::AllocationFailed;
        }
        LiquidSolverState next;
        next.Config = config;
        const LiquidResult result = PrepareConfig(next.Config, next.Grid);
        if (result != LiquidResult::Success)
        {
            return result;
        }
        if (!next.Grid.Resize(next.Config))
        {
            return LiquidResult::AllocationFailed;
        }
        UpdateObstacleGeometry(next.Grid);
        *m_State = std::move(next);
        return LiquidResult::Success;
    }

    LiquidResult LiquidSolver::SetObstacles(Container::Span<const LiquidObstacle> obstacles)
    {
        if (!IsInitialized())
        {
            return LiquidResult::NotInitialized;
        }
        if ((!obstacles.empty() && !obstacles.data()) || obstacles.size() > SIZE_MAX / sizeof(LiquidObstacle))
        {
            return LiquidResult::InvalidObstacle;
        }
        for (const auto& obstacle : obstacles)
        {
            if (!obstacle.Distance)
            {
                return LiquidResult::InvalidObstacle;
            }
        }

        auto& grid = m_State->Grid;
        if (obstacles.empty())
        {
            constexpr double NoSolidDistance = 1.0e30; // LiquidGrid::Resize と同じ仮の距離に戻す。
            std::fill(grid.SolidDistance.begin(), grid.SolidDistance.end(), NoSolidDistance);
        }
        else
        {
            try
            {
                // 重なりで隠れる物の値も検査する。全帯の成功が分かるまで元の格子には触れない。
                Container::VariableArray<double> distances(grid.NodeCount());
                const LiquidParallel parallel{m_State->Config.Jobs, m_State->Config.BandSize};
                if (!SampleObstacles(grid, obstacles, parallel, distances))
                {
                    return LiquidResult::InvalidObstacle;
                }
                grid.SolidDistance.swap(distances);
            }
            catch (const std::bad_alloc&)
            {
                return LiquidResult::AllocationFailed;
            }
        }
        UpdateObstacleGeometry(grid);
        return LiquidResult::Success;
    }

    LiquidResult LiquidSolver::SetSources(Container::Span<const LiquidSource> sources)
    {
        if (!IsInitialized())
        {
            return LiquidResult::NotInitialized;
        }
        if ((!sources.empty() && !sources.data()) || sources.size() > m_State->Sources.max_size() ||
            !std::all_of(sources.begin(), sources.end(), IsValidSource))
        {
            return LiquidResult::InvalidSource;
        }
        try
        {
            Container::VariableArray<LiquidSource> next;
            next.reserve(sources.size());
            for (const auto& source : sources)
            {
                next.push_back(source);
                next.back().Direction = NormalizeDirection(source.Direction);
            }
            Container::VariableArray<uint8_t> fired(sources.size(), 0);
            m_State->Sources.swap(next);
            m_State->SourceFired.swap(fired);
        }
        catch (const std::bad_alloc&)
        {
            return LiquidResult::AllocationFailed;
        }
        return LiquidResult::Success;
    }

    bool LiquidSolver::IsInitialized() const noexcept
    {
        return m_State && m_State->Grid.NX != 0;
    }

    const LiquidSolverConfig& LiquidSolver::GetConfig() const noexcept
    {
        // 初期化前の読み取りで、既定値を使用中の設定と誤認させない。
        static constexpr LiquidSolverConfig EmptyConfig{
            .CellCountX = 0, .CellCountY = 0, .CellCountZ = 0, .CellSize = 0.0, .Origin = {}, .Gravity = {},
            .CflNumber = 0.0, .MaxTimeStep = 0.0, .MinTimeStep = 0.0, .ParticlesPerCellAxis = 0,
            .PressureTolerance = 0.0, .PressureMaxIterations = 0, .PreconditionerTau = 0.0, .PreconditionerSigma = 0.0,
            .MaxParticleCount = 0};
        return IsInitialized() ? m_State->Config : EmptyConfig;
    }

    double LiquidSolver::GetElapsedTime() const noexcept
    {
        return IsInitialized() ? m_State->ElapsedTime : 0.0;
    }

    uint64_t LiquidSolver::GetStepIndex() const noexcept
    {
        return IsInitialized() ? m_State->StepIndex : 0;
    }

    size_t LiquidSolver::GetParticleCount() const noexcept
    {
        return IsInitialized() ? m_State->Particles.Count() : 0;
    }

    Container::Span<const LiquidVector3> LiquidSolver::GetParticlePositions() const noexcept
    {
        if (!IsInitialized())
        {
            return {};
        }
        return m_State->Particles.Position;
    }

    Container::Span<const LiquidVector3> LiquidSolver::GetParticleVelocities() const noexcept
    {
        if (!IsInitialized())
        {
            return {};
        }
        return m_State->Particles.Velocity;
    }

    uint64_t LiquidSolver::ComputeStateHash() const noexcept
    {
        if (!IsInitialized())
        {
            return 0;
        }
        uint64_t hash = 14695981039346656037ULL; // FNV-1a の 64 ビット版の初期値。
        const auto& particles = m_State->Particles;
        HashWord(hash, particles.Count());
        for (size_t i = 0; i < particles.Count(); ++i)
        {
            HashVector(hash, particles.Position[i]);
            HashVector(hash, particles.Velocity[i]);
            HashVector(hash, particles.AffineX[i]);
            HashVector(hash, particles.AffineY[i]);
            HashVector(hash, particles.AffineZ[i]);
        }
        HashWord(hash, std::bit_cast<uint64_t>(m_State->ElapsedTime));
        HashWord(hash, m_State->StepIndex);
        return hash;
    }
}

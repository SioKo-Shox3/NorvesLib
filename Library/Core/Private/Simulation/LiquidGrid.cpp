/**
 * @file LiquidGrid.cpp
 * @brief 液体の格子と粒を確保し、升目ごとの索引と格子上の補間を提供する。
 */

#include "Simulation/LiquidGrid.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>
#include <utility>

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    namespace
    {
        // 補間の戻り値で異常を伝え、呼び出し側で計算を止められるようにする。
        constexpr double InvalidSample = std::numeric_limits<double>::quiet_NaN();

        bool IsFinite(const LiquidVector3& value) noexcept
        {
            return std::isfinite(value.X) && std::isfinite(value.Y) && std::isfinite(value.Z);
        }

        void ShrinkParticles(LiquidParticles& particles, size_t count) noexcept
        {
            particles.Position.resize(count);
            particles.Velocity.resize(count);
            particles.AffineX.resize(count);
            particles.AffineY.resize(count);
            particles.AffineZ.resize(count);
        }

        LiquidVector3 GridPosition(const LiquidGrid& grid, const LiquidVector3& position) noexcept
        {
            if (grid.CellSize <= 0.0)
            {
                return {InvalidSample, InvalidSample, InvalidSample};
            }
            return {(position.X - grid.Origin.X) / grid.CellSize,
                    (position.Y - grid.Origin.Y) / grid.CellSize,
                    (position.Z - grid.Origin.Z) / grid.CellSize};
        }

        size_t CellCoordinate(double coordinate, size_t count) noexcept
        {
            // 負の値や整数の範囲を超える値を size_t に変換しない。
            if (!(coordinate > 0.0) || count == 0)
            {
                return 0;
            }
            return coordinate >= static_cast<double>(count) ? count - 1 : static_cast<size_t>(coordinate);
        }

        bool LocateCell(const LiquidGrid& grid, const LiquidVector3& position, size_t& i, size_t& j, size_t& k) noexcept
        {
            const LiquidVector3 p = GridPosition(grid, position);
            i = CellCoordinate(p.X, grid.NX);
            j = CellCoordinate(p.Y, grid.NY);
            k = CellCoordinate(p.Z, grid.NZ);
            return IsFinite(p);
        }

        struct SampleAxis
        {
            size_t Lower;
            size_t Upper;
            double Fraction;
        };

        SampleAxis LocateSamples(double coordinate, size_t count) noexcept
        {
            if (count == 1)
            {
                return {0, 0, 0.0};
            }
            // 上端でも最後の区間を使う。節点上でその区間の勾配を求められるようにするため。
            if (coordinate >= static_cast<double>(count - 1))
            {
                return {count - 2, count - 1, 1.0};
            }
            if (coordinate <= 0.0)
            {
                return {0, 1, 0.0};
            }
            const size_t lower = static_cast<size_t>(coordinate);
            return {lower, lower + 1, coordinate - static_cast<double>(lower)};
        }

        double Bilinear(double v00, double v10, double v01, double v11, double x, double y) noexcept
        {
            const double low = (1.0 - x) * v00 + x * v10;
            const double high = (1.0 - x) * v01 + x * v11;
            return (1.0 - y) * low + y * high;
        }

        // 末尾の 3 桁は X、Y、Z の順に、下側の標本を 0、上側の標本を 1 で表す。
        struct SampleBox
        {
            double V000, V100, V010, V110;
            double V001, V101, V011, V111;
            double X, Y, Z;

            double Value() const noexcept
            {
                const double low = Bilinear(V000, V100, V010, V110, X, Y);
                const double high = Bilinear(V001, V101, V011, V111, X, Y);
                return (1.0 - Z) * low + Z * high;
            }

            LiquidVector3 Gradient(double cellSize) const noexcept
            {
                // 三線形補間を各軸で微分すると、平行な 4 辺での差を残りの 2 軸で補間した値になる。
                return {Bilinear(V100 - V000, V110 - V010, V101 - V001, V111 - V011, Y, Z) / cellSize,
                        Bilinear(V010 - V000, V110 - V100, V011 - V001, V111 - V101, X, Z) / cellSize,
                        Bilinear(V001 - V000, V101 - V100, V011 - V010, V111 - V110, X, Y) / cellSize};
            }
        };

        SampleBox Gather(const Container::VariableArray<double>& values, size_t nx, size_t ny, size_t nz,
                         double x, double y, double z) noexcept
        {
            const SampleAxis i = LocateSamples(x, nx);
            const SampleAxis j = LocateSamples(y, ny);
            const SampleAxis k = LocateSamples(z, nz);
            const auto at = [&](size_t a, size_t b, size_t c)
            {
                return values[(c * ny + b) * nx + a];
            };
            return {at(i.Lower, j.Lower, k.Lower), at(i.Upper, j.Lower, k.Lower),
                    at(i.Lower, j.Upper, k.Lower), at(i.Upper, j.Upper, k.Lower),
                    at(i.Lower, j.Lower, k.Upper), at(i.Upper, j.Lower, k.Upper),
                    at(i.Lower, j.Upper, k.Upper), at(i.Upper, j.Upper, k.Upper),
                    i.Fraction, j.Fraction, k.Fraction};
        }
    }

    bool LiquidGrid::Resize(const LiquidSolverConfig& config) noexcept
    {
        const size_t nx = config.CellCountX;
        const size_t ny = config.CellCountY;
        const size_t nz = config.CellCountZ;
        if (nx == 0 || ny == 0 || nz == 0 || nx == SIZE_MAX || ny == SIZE_MAX || nz == SIZE_MAX ||
            !std::isfinite(config.CellSize) || config.CellSize <= 0.0 || !IsFinite(config.Origin))
        {
            return false;
        }
        // 最も要素数の多い節点の配列が収まれば、各面と升目の添字の積も収まる。
        if (nx + 1 > SolidDistance.max_size() / (ny + 1) / (nz + 1))
        {
            return false;
        }

        try
        {
            LiquidGrid next;
            next.NX = nx;
            next.NY = ny;
            next.NZ = nz;
            next.CellSize = config.CellSize;
            next.Origin = config.Origin;
            std::copy_n(config.Boundaries, 6, next.Boundaries);

            next.U.resize(next.UCount());
            next.V.resize(next.VCount());
            next.W.resize(next.WCount());
            next.WeightU.resize(next.UCount());
            next.WeightV.resize(next.VCount());
            next.WeightW.resize(next.WCount());
            next.OpenU.assign(next.UCount(), 1.0);
            next.OpenV.assign(next.VCount(), 1.0);
            next.OpenW.assign(next.WCount(), 1.0);
            constexpr double NoSolidDistance = 1.0e30; // 遮る物がないときも補間できるよう、仮に大きな有限値を置く。
            next.SolidDistance.assign(next.NodeCount(), NoSolidDistance);
            next.CellType.assign(next.CellCount(), LiquidCellType::Air);
            next.Pressure.resize(next.CellCount());
            *this = std::move(next);
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
        return true;
    }

    bool LiquidParticles::Append(LiquidVector3 position, LiquidVector3 velocity, LiquidVector3 affineX,
                                 LiquidVector3 affineY, LiquidVector3 affineZ) noexcept
    {
        const size_t count = Count();
        if (count >= UINT32_MAX || count >= Position.max_size() || !IsFinite(position) || !IsFinite(velocity) ||
            !IsFinite(affineX) || !IsFinite(affineY) || !IsFinite(affineZ))
        {
            return false;
        }

        try
        {
            Position.push_back(position);
            Velocity.push_back(velocity);
            AffineX.push_back(affineX);
            AffineY.push_back(affineY);
            AffineZ.push_back(affineZ);
        }
        catch (const std::bad_alloc&)
        {
            // 一部の配列だけ伸びた場合も、元の粒と番号の対応を保つ。
            ShrinkParticles(*this, count);
            return false;
        }
        return true;
    }

    bool LiquidParticles::Compact(Container::Span<const uint32_t> keep) noexcept
    {
        if (!keep.empty() && !keep.data())
        {
            return false;
        }
        for (size_t dst = 0; dst < keep.size(); ++dst)
        {
            if (keep[dst] >= Count() || (dst != 0 && keep[dst] <= keep[dst - 1]))
            {
                return false;
            }
        }

        // 残す番号は昇順なので、前に詰めても未処理の粒に上書きしない。
        for (size_t dst = 0; dst < keep.size(); ++dst)
        {
            const size_t src = keep[dst];
            if (dst != src)
            {
                Position[dst] = Position[src];
                Velocity[dst] = Velocity[src];
                AffineX[dst] = AffineX[src];
                AffineY[dst] = AffineY[src];
                AffineZ[dst] = AffineZ[src];
            }
        }
        ShrinkParticles(*this, keep.size());
        return true;
    }

    void LocateLiquidCell(const LiquidGrid& grid, const LiquidVector3& position, size_t& i, size_t& j, size_t& k) noexcept
    {
        LocateCell(grid, position, i, j, k);
    }

    bool BuildLiquidParticleBins(const LiquidGrid& grid, const LiquidParticles& particles, LiquidParticleBins& bins)
    {
        const size_t cells = grid.CellCount();
        const size_t count = particles.Count();
        if (cells == 0 || cells >= bins.CellStart.max_size() || count > UINT32_MAX || count > bins.Order.max_size())
        {
            return false;
        }

        try
        {
            bins.Order.resize(count);
            bins.CellStart.assign(cells + 1, 0);
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }

        for (const LiquidVector3& position : particles.Position)
        {
            size_t i, j, k;
            if (!LocateCell(grid, position, i, j, k))
            {
                return false;
            }
            ++bins.CellStart[grid.CellIndex(i, j, k)];
        }
        // いったん各升目の終端を求める。最後の 1 要素には粒の総数が残る。
        for (size_t cell = 1; cell <= cells; ++cell)
        {
            bins.CellStart[cell] += bins.CellStart[cell - 1];
        }
        // 後ろの粒から終端に書き込むと、粒は元の順に並び、各升目の先頭が残る。
        for (size_t n = count; n > 0; --n)
        {
            size_t i, j, k;
            LocateLiquidCell(grid, particles.Position[n - 1], i, j, k);
            const size_t cell = grid.CellIndex(i, j, k);
            bins.Order[--bins.CellStart[cell]] = static_cast<uint32_t>(n - 1);
        }
        return true;
    }

    LiquidVector3 SampleLiquidVelocity(const LiquidGrid& grid, const LiquidVector3& position) noexcept
    {
        const LiquidVector3 p = GridPosition(grid, position);
        if (!IsFinite(p))
        {
            return {InvalidSample, InvalidSample, InvalidSample};
        }
        // 面の法線に直交する 2 軸では、最初の標本が原点から升目の幅の半分だけずれている。
        return {Gather(grid.U, grid.NX + 1, grid.NY, grid.NZ, p.X, p.Y - 0.5, p.Z - 0.5).Value(),
                Gather(grid.V, grid.NX, grid.NY + 1, grid.NZ, p.X - 0.5, p.Y, p.Z - 0.5).Value(),
                Gather(grid.W, grid.NX, grid.NY, grid.NZ + 1, p.X - 0.5, p.Y - 0.5, p.Z).Value()};
    }

    double SampleLiquidSolidDistance(const LiquidGrid& grid, const LiquidVector3& position) noexcept
    {
        const LiquidVector3 p = GridPosition(grid, position);
        if (!IsFinite(p))
        {
            return InvalidSample;
        }
        return Gather(grid.SolidDistance, grid.NX + 1, grid.NY + 1, grid.NZ + 1, p.X, p.Y, p.Z).Value();
    }

    LiquidVector3 SampleLiquidSolidGradient(const LiquidGrid& grid, const LiquidVector3& position) noexcept
    {
        const LiquidVector3 p = GridPosition(grid, position);
        if (!IsFinite(p))
        {
            return {InvalidSample, InvalidSample, InvalidSample};
        }
        const auto box = Gather(grid.SolidDistance, grid.NX + 1, grid.NY + 1, grid.NZ + 1, p.X, p.Y, p.Z);
        const LiquidVector3 gradient = box.Gradient(grid.CellSize);
        if (!IsFinite(gradient))
        {
            return {InvalidSample, InvalidSample, InvalidSample};
        }
        constexpr double MinLength = 1.0e-12; // 距離の勾配がほぼ 0 とみなせる仮のしきい値。
        if (std::hypot(gradient.X, gradient.Y, gradient.Z) < MinLength)
        {
            return {0.0, 1.0, 0.0};
        }
        return gradient;
    }
}

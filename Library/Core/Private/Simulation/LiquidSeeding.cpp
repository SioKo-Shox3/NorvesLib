/**
 * @file LiquidSeeding.cpp
 * @brief 升目を小さな箱に分け、既存の粒と重ならない枠に源の粒と補充の粒を置く。
 */

#include "Simulation/LiquidSeeding.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <new>

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    namespace
    {
        using SourceRange = LiquidSeedingWorkspace::SourceRange;

        // 設定の上限は 1 辺 4 分割なので、升目の全ての枠を 64 ビットで表せる。
        constexpr uint32_t MaxAxis = 4;
        constexpr uint32_t MaxSlots = MaxAxis * MaxAxis * MaxAxis;

        bool IsFinite(const LiquidVector3& v) noexcept
        {
            return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
        }

        double Dot(const LiquidVector3& a, const LiquidVector3& b) noexcept
        {
            return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        }

        LiquidVector3 Cross(const LiquidVector3& a, const LiquidVector3& b) noexcept
        {
            return {a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X};
        }

        bool PrepareAxes(const LiquidSource& source, SourceRange& range) noexcept
        {
            if (source.Shape == LiquidSourceShape::Sphere)
            {
                return std::isfinite(source.Radius);
            }

            const LiquidVector3& z = source.Direction;
            LiquidVector3 up = source.Up;
            if (!IsFinite(up) || !IsFinite(z) || !IsFinite(source.HalfExtents))
            {
                return false;
            }
            // 大きな Up でも外積があふれないよう、向きを変えずに最大成分を 1 にそろえる。
            const double scale = (std::max)({std::abs(up.X), std::abs(up.Y), std::abs(up.Z)});
            if (scale > 0.0)
            {
                up = {up.X / scale, up.Y / scale, up.Z / scale};
            }
            LiquidVector3 x = Cross(up, z);
            double length = std::hypot(x.X, x.Y, x.Z);
            constexpr double ParallelTolerance = 1.0e-12; // ほぼ平行で丸め誤差が向きを左右する範囲の仮の値。
            if (length < ParallelTolerance)
            {
                // Z 軸との内積の絶対値が小さい方を選べば、逆向きでも外積の長さを確保できる。
                up = std::abs(z.Y) <= std::abs(z.X) ? LiquidVector3{0.0, 1.0, 0.0} : LiquidVector3{1.0, 0.0, 0.0};
                x = Cross(up, z);
                length = std::hypot(x.X, x.Y, x.Z);
            }
            if (!(length > 0.0) || !std::isfinite(length))
            {
                return false;
            }
            range.AxisX = {x.X / length, x.Y / length, x.Z / length};
            range.AxisY = Cross(z, range.AxisX);
            return IsFinite(range.AxisY);
        }

        bool Contains(const LiquidSource& source, const SourceRange& range, const LiquidVector3& position,
                      bool& bNumericalFailure) noexcept
        {
            const LiquidVector3 d{position.X - source.Center.X, position.Y - source.Center.Y,
                                  position.Z - source.Center.Z};
            if (!IsFinite(d))
            {
                bNumericalFailure = true;
                return false;
            }
            if (source.Shape == LiquidSourceShape::Sphere)
            {
                const double distance = std::hypot(d.X, d.Y, d.Z);
                bNumericalFailure = !std::isfinite(distance);
                return !bNumericalFailure && distance <= source.Radius;
            }

            const LiquidVector3 local{Dot(d, range.AxisX), Dot(d, range.AxisY), Dot(d, source.Direction)};
            bNumericalFailure = !IsFinite(local);
            return !bNumericalFailure && std::abs(local.X) <= source.HalfExtents.X &&
                   std::abs(local.Y) <= source.HalfExtents.Y && std::abs(local.Z) <= source.HalfExtents.Z;
        }

        bool ClipAxis(double center, double extent, double origin, double cellSize, size_t count,
                      size_t& first, size_t& last, bool& bNumericalFailure) noexcept
        {
            const double low = (center - extent - origin) / cellSize;
            const double high = (center + extent - origin) / cellSize;
            if (!std::isfinite(low) || !std::isfinite(high))
            {
                bNumericalFailure = true;
                return false;
            }
            if (high < 0.0 || low >= static_cast<double>(count))
            {
                return false;
            }
            first = low <= 0.0 ? 0 : static_cast<size_t>(low);
            last = high >= static_cast<double>(count) ? count - 1 : static_cast<size_t>(high);
            return true;
        }

        bool LocateSource(const LiquidGrid& grid, const LiquidSource& source, SourceRange& range,
                          bool& bNumericalFailure) noexcept
        {
            if (!PrepareAxes(source, range))
            {
                bNumericalFailure = true;
                return false;
            }
            LiquidVector3 extent{source.Radius, source.Radius, source.Radius};
            if (source.Shape == LiquidSourceShape::Box)
            {
                // 各辺の半分を格子の軸へ投影し、絶対値の和で回転後の箱を囲む。
                const auto project = [&](double x, double y, double z)
                {
                    return Dot({std::abs(x), std::abs(y), std::abs(z)}, source.HalfExtents);
                };
                extent = {project(range.AxisX.X, range.AxisY.X, source.Direction.X),
                          project(range.AxisX.Y, range.AxisY.Y, source.Direction.Y),
                          project(range.AxisX.Z, range.AxisY.Z, source.Direction.Z)};
            }
            if (!IsFinite(extent))
            {
                bNumericalFailure = true;
                return false;
            }
            size_t minZ;
            if (!ClipAxis(source.Center.X, extent.X, grid.Origin.X, grid.CellSize, grid.NX,
                          range.MinX, range.MaxX, bNumericalFailure) ||
                !ClipAxis(source.Center.Y, extent.Y, grid.Origin.Y, grid.CellSize, grid.NY,
                          range.MinY, range.MaxY, bNumericalFailure) ||
                !ClipAxis(source.Center.Z, extent.Z, grid.Origin.Z, grid.CellSize, grid.NZ,
                          minZ, range.MaxZ, bNumericalFailure))
            {
                return false;
            }
            range.Cell = grid.CellIndex(range.MinX, range.MinY, minZ);
            return true;
        }

        struct CellCoordinates
        {
            size_t X, Y, Z;

            CellCoordinates(const LiquidGrid& grid, size_t cell) noexcept
                : X(cell % grid.NX), Y(cell / grid.NX % grid.NY), Z(cell / (grid.NX * grid.NY))
            {
            }
        };

        bool AdvanceRange(const LiquidGrid& grid, SourceRange& range, const CellCoordinates& c) noexcept
        {
            if (c.X < range.MaxX)
            {
                ++range.Cell;
            }
            else if (c.Y < range.MaxY)
            {
                range.Cell = grid.CellIndex(range.MinX, c.Y + 1, c.Z);
            }
            else if (c.Z < range.MaxZ)
            {
                range.Cell = grid.CellIndex(range.MinX, range.MinY, c.Z + 1);
            }
            else
            {
                return false;
            }
            return true;
        }

        // SplitMix64 の混合関数を使い、隣り合う升目や歩でも位置のずれが偏らないようにする。
        uint64_t Mix(uint64_t value) noexcept
        {
            value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
            value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
            return value ^ (value >> 31);
        }

        uint64_t StepSeed(uint64_t seed, uint64_t stepIndex, bool bRefill) noexcept
        {
            // 同じ歩の源と補充には別の乱数列を使う。
            return Mix(Mix(seed + 0x9e3779b97f4a7c15ULL) + stepIndex) ^ (bRefill ? 0xd1b54a32d192ed03ULL : 0ULL);
        }

        LiquidVector3 SlotPosition(const LiquidGrid& grid, const CellCoordinates& c, uint32_t axis,
                                   uint32_t slot, uint64_t cellSeed) noexcept
        {
            const uint64_t key = Mix(cellSeed + slot);
            const auto coordinate = [&](double origin, size_t cell, uint32_t part, uint64_t component)
            {
                // 各枠の両端を 1/8 ずつ空け、隣の枠の粒と極端に近づくのを防ぐ。
                const double fraction = static_cast<double>(Mix(key + component) >> 11) * 0x1.0p-53;
                const double offset = (part + 0.125 + 0.75 * fraction) / axis;
                return origin + grid.CellSize * (static_cast<double>(cell) + offset);
            };
            return {coordinate(grid.Origin.X, c.X, slot % axis, 0),
                    coordinate(grid.Origin.Y, c.Y, slot / axis % axis, 1),
                    coordinate(grid.Origin.Z, c.Z, slot / (axis * axis), 2)};
        }

        uint64_t SlotBit(const LiquidGrid& grid, const CellCoordinates& c, const LiquidVector3& p,
                         uint32_t axis, bool bClamp) noexcept
        {
            const LiquidVector3 local{(p.X - grid.Origin.X) / grid.CellSize - static_cast<double>(c.X),
                                      (p.Y - grid.Origin.Y) / grid.CellSize - static_cast<double>(c.Y),
                                      (p.Z - grid.Origin.Z) / grid.CellSize - static_cast<double>(c.Z)};
            if (!IsFinite(local) || (!bClamp && (local.X < 0.0 || local.X >= 1.0 || local.Y < 0.0 ||
                                                 local.Y >= 1.0 || local.Z < 0.0 || local.Z >= 1.0)))
            {
                return 0;
            }
            const auto part = [axis](double coordinate)
            {
                // 領域の外から端の升目に分類された粒も、最も近い枠に数える。
                const double scaled = std::clamp(coordinate, 0.0, 1.0) * axis;
                return (std::min)(static_cast<uint32_t>(scaled), axis - 1);
            };
            const uint32_t slot = part(local.X) + axis * (part(local.Y) + axis * part(local.Z));
            return uint64_t{1} << slot;
        }

        bool OccupiedSlots(const LiquidGrid& grid, const LiquidParticleBins& bins, const LiquidParticles& particles,
                           size_t cell, uint32_t axis, uint64_t& occupied) noexcept
        {
            const CellCoordinates c(grid, cell);
            occupied = 0;
            for (size_t n = bins.CellStart[cell]; n < bins.CellStart[cell + 1]; ++n)
            {
                const LiquidVector3& p = particles.Position[bins.Order[n]];
                const uint64_t bit = SlotBit(grid, c, p, axis, true);
                if (bit == 0)
                {
                    return false;
                }
                occupied |= bit;
            }
            return true;
        }

        // 重なる源の優先順位と、配列に足す順番を分けるため、1 升目分だけ候補を保持する。
        struct CellSeeds
        {
            LiquidVector3 Position[MaxSlots];
            LiquidVector3 Velocity[MaxSlots];
            uint64_t Selected;
            uint32_t Remaining;

            bool Select(const LiquidGrid& grid, const CellCoordinates& c, uint32_t axis, uint64_t cellSeed,
                        uint64_t occupied, const LiquidSource* source, const SourceRange* range) noexcept
            {
                const uint32_t slots = axis * axis * axis;
                // 少数だけ補うときも、毎回同じ側の枠を選ばないようにする。
                const uint32_t first = static_cast<uint32_t>(cellSeed % slots);
                for (uint32_t n = 0; n < slots && Remaining != 0; ++n)
                {
                    const uint32_t slot = (first + n) % slots;
                    const uint64_t bit = uint64_t{1} << slot;
                    if (((occupied | Selected) & bit) != 0)
                    {
                        continue;
                    }
                    const LiquidVector3 p = SlotPosition(grid, c, axis, slot, cellSeed);
                    // 原点が大きく丸めで別の枠に移った場合も、誤った升目に粒を置かない。
                    if (SlotBit(grid, c, p, axis, false) != bit)
                    {
                        return false;
                    }
                    bool bNumericalFailure = false;
                    if (source && !Contains(*source, *range, p, bNumericalFailure))
                    {
                        if (bNumericalFailure)
                        {
                            return false;
                        }
                        continue;
                    }
                    const double distance = SampleLiquidSolidDistance(grid, p);
                    if (!std::isfinite(distance))
                    {
                        return false;
                    }
                    if (distance <= 0.0)
                    {
                        continue;
                    }
                    Position[slot] = p;
                    if (source)
                    {
                        const LiquidVector3& d = source->Direction;
                        Velocity[slot] = {d.X * source->Speed, d.Y * source->Speed, d.Z * source->Speed};
                    }
                    else
                    {
                        Velocity[slot] = SampleLiquidVelocity(grid, p);
                    }
                    if (!IsFinite(Velocity[slot]))
                    {
                        return false;
                    }
                    Selected |= bit;
                    --Remaining;
                }
                return true;
            }

            bool Append(LiquidParticles& particles, size_t limit, LiquidSeedingResult& result) const noexcept
            {
                for (uint64_t bits = Selected; bits != 0; bits &= bits - 1)
                {
                    const int slot = std::countr_zero(bits);
                    if (particles.Count() >= limit)
                    {
                        ++result.Dropped;
                    }
                    else if (particles.Append(Position[slot], Velocity[slot]))
                    {
                        ++result.Added;
                    }
                    else
                    {
                        return false;
                    }
                }
                return true;
            }
        };

        bool CanRefillCell(const LiquidGrid& grid, const LiquidParticleBins& bins, size_t cell,
                           uint32_t target, uint32_t maximum) noexcept
        {
            const CellCoordinates c(grid, cell);
            // 壁と固体は目標数とみなし、反対側の粒の過不足だけで判断する。
            const auto boundaryCount = [&](LiquidFace face)
            {
                return grid.Boundaries[static_cast<size_t>(face)] == LiquidBoundaryType::Wall ? target : 0u;
            };
            const auto neighborCount = [&](size_t neighbor)
            {
                if (grid.CellType[neighbor] == LiquidCellType::Solid)
                {
                    return target;
                }
                // 空気は 0 個。過密な升目はこの歩で残す分だけを数える。
                return (std::min)(bins.CellStart[neighbor + 1] - bins.CellStart[neighbor], maximum);
            };
            // 液面や、周囲も一緒に薄くなった層には足さない。各軸の両隣で平均が目標に届く所だけを補う。
            const auto covered = [target](uint64_t low, uint64_t high)
            {
                return low != 0 && high != 0 && low + high >= 2 * target;
            };
            const size_t plane = grid.NX * grid.NY;
            return covered(c.X == 0 ? boundaryCount(LiquidFace::MinX) : neighborCount(cell - 1),
                           c.X + 1 == grid.NX ? boundaryCount(LiquidFace::MaxX) : neighborCount(cell + 1)) &&
                   covered(c.Y == 0 ? boundaryCount(LiquidFace::MinY) : neighborCount(cell - grid.NX),
                           c.Y + 1 == grid.NY ? boundaryCount(LiquidFace::MaxY) : neighborCount(cell + grid.NX)) &&
                   covered(c.Z == 0 ? boundaryCount(LiquidFace::MinZ) : neighborCount(cell - plane),
                           c.Z + 1 == grid.NZ ? boundaryCount(LiquidFace::MaxZ) : neighborCount(cell + plane));
        }
    }

    bool IsInsideLiquidSource(const LiquidSource& source, const LiquidVector3& position) noexcept
    {
        SourceRange range{};
        bool bNumericalFailure = false;
        return PrepareAxes(source, range) && Contains(source, range, position, bNumericalFailure);
    }

    LiquidSeedingResult EmitLiquidSources(Container::Span<const LiquidSource> sources, Container::Span<uint8_t> fired,
                                          double time, uint64_t stepIndex, const LiquidGrid& grid,
                                          const LiquidParticleBins& bins, LiquidParticles& particles,
                                          const LiquidSeedingSettings& settings, LiquidSeedingWorkspace& workspace)
    {
        LiquidSeedingResult result;
        const uint32_t axis = settings.ParticlesPerCellAxis;
        workspace.bNumericalFailure = !std::isfinite(time);
        if (workspace.bNumericalFailure || axis == 0 || axis > MaxAxis || fired.size() < sources.size())
        {
            result.bFailed = true;
            return result;
        }

        auto& ranges = workspace.Ranges;
        ranges.clear();
        try
        {
            for (size_t i = 0; i < sources.size(); ++i)
            {
                const LiquidSource& source = sources[i];
                if (time < source.StartTime ||
                    (source.Mode == LiquidSourceMode::Once ? fired[i] != 0 : time >= source.EndTime))
                {
                    continue;
                }
                SourceRange range{};
                range.SourceIndex = i;
                if (LocateSource(grid, source, range, workspace.bNumericalFailure))
                {
                    ranges.push_back(range);
                }
                else if (workspace.bNumericalFailure)
                {
                    result.bFailed = true;
                    return result;
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            result.bFailed = true;
            return result;
        }

        // 各源が次に訪れる升目を小さい順に取り出す。源の間にある空の領域は走査しない。
        const auto later = [](const SourceRange& a, const SourceRange& b)
        {
            return a.Cell == b.Cell ? a.SourceIndex > b.SourceIndex : a.Cell > b.Cell;
        };
        std::make_heap(ranges.begin(), ranges.end(), later);
        const uint32_t target = axis * axis * axis;
        const uint64_t seed = StepSeed(settings.Seed, stepIndex, false);
        CellSeeds seeds;
        while (!ranges.empty())
        {
            const size_t cell = ranges.front().Cell;
            const CellCoordinates c(grid, cell);
            const uint32_t count = bins.CellStart[cell + 1] - bins.CellStart[cell];
            const bool bFill = count < target && grid.CellType[cell] != LiquidCellType::Solid;
            uint64_t occupied = 0;
            if (bFill && !OccupiedSlots(grid, bins, particles, cell, axis, occupied))
            {
                workspace.bNumericalFailure = true;
                result.bFailed = true;
                return result;
            }
            seeds.Selected = 0;
            seeds.Remaining = bFill ? target - count : 0;
            do
            {
                std::pop_heap(ranges.begin(), ranges.end(), later);
                SourceRange& range = ranges.back();
                if (seeds.Remaining != 0 && !seeds.Select(grid, c, axis, Mix(seed + cell), occupied,
                                                          &sources[range.SourceIndex], &range))
                {
                    workspace.bNumericalFailure = true;
                    result.bFailed = true;
                    return result;
                }
                if (AdvanceRange(grid, range, c))
                {
                    std::push_heap(ranges.begin(), ranges.end(), later);
                }
                else
                {
                    ranges.pop_back();
                }
            } while (!ranges.empty() && ranges.front().Cell == cell);

            if (!seeds.Append(particles, settings.MaxParticleCount, result))
            {
                result.bFailed = true;
                return result;
            }
        }

        // 上限に達していても、Once の放出を次の歩へ持ち越さない。
        for (size_t i = 0; i < sources.size(); ++i)
        {
            if (sources[i].Mode == LiquidSourceMode::Once && time >= sources[i].StartTime)
            {
                fired[i] = 1;
            }
        }
        return result;
    }

    LiquidSeedingResult BalanceLiquidParticles(const LiquidGrid& grid, const LiquidParticleBins& bins,
                                               LiquidParticles& particles, uint64_t stepIndex,
                                               const LiquidSeedingSettings& settings, LiquidSeedingWorkspace& workspace)
    {
        LiquidSeedingResult result;
        workspace.bNumericalFailure = false;
        const uint32_t axis = settings.ParticlesPerCellAxis;
        if (axis == 0 || axis > MaxAxis)
        {
            result.bFailed = true;
            return result;
        }
        const uint32_t target = axis * axis * axis;
        auto& keep = workspace.Keep;
        auto& refills = workspace.Refills;
        keep.clear();
        refills.clear();
        try
        {
            for (size_t cell = 0; cell < grid.CellCount(); ++cell)
            {
                if (grid.CellType[cell] != LiquidCellType::Fluid)
                {
                    continue;
                }
                const size_t begin = bins.CellStart[cell];
                const size_t end = bins.CellStart[cell + 1];
                if (end - begin > settings.MaxPerCell)
                {
                    // 過密な升目がなければ、全粒の印を用意する必要はない。
                    if (keep.empty())
                    {
                        keep.assign(particles.Count(), 1);
                    }
                    for (size_t n = begin + settings.MaxPerCell; n < end; ++n)
                    {
                        keep[bins.Order[n]] = 0;
                    }
                }
                else if (end - begin < settings.MinPerCell &&
                         CanRefillCell(grid, bins, cell, target, settings.MaxPerCell))
                {
                    uint64_t occupied;
                    if (!OccupiedSlots(grid, bins, particles, cell, axis, occupied))
                    {
                        workspace.bNumericalFailure = true;
                        result.bFailed = true;
                        return result;
                    }
                    refills.push_back({cell, occupied});
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            result.bFailed = true;
            return result;
        }

        if (!keep.empty())
        {
            // 残す印を元の粒の番号に置き換える。書き込み先は読み取り位置を追い越さない。
            size_t count = 0;
            for (size_t n = 0; n < keep.size(); ++n)
            {
                if (keep[n] != 0)
                {
                    keep[count++] = static_cast<uint32_t>(n);
                }
            }
            keep.resize(count);
            const size_t before = particles.Count();
            if (!particles.Compact(keep))
            {
                result.bFailed = true;
                return result;
            }
            result.Removed = before - count;
        }

        const uint64_t seed = StepSeed(settings.Seed, stepIndex, true);
        CellSeeds seeds;
        for (const auto& refill : refills)
        {
            const size_t cell = refill.Cell;
            const uint32_t count = bins.CellStart[cell + 1] - bins.CellStart[cell];
            seeds.Selected = 0;
            seeds.Remaining = settings.MinPerCell - count;
            const CellCoordinates c(grid, cell);
            if (!seeds.Select(grid, c, axis, Mix(seed + cell), refill.Occupied, nullptr, nullptr))
            {
                workspace.bNumericalFailure = true;
                result.bFailed = true;
                return result;
            }
            if (!seeds.Append(particles, settings.MaxParticleCount, result))
            {
                result.bFailed = true;
                return result;
            }
        }
        return result;
    }
}

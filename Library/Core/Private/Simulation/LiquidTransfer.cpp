/**
 * @file LiquidTransfer.cpp
 * @brief APIC 法で粒と格子の速度を受け渡し、既知の面から隣の面へ速度を延ばす。
 */

#include "Simulation/LiquidTransfer.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    namespace
    {
        using Container::VariableArray;

        enum class Axis
        {
            X,
            Y,
            Z
        };

        struct FaceLayout
        {
            size_t NX, NY, NZ;
            LiquidVector3 Offset;

            // 法線方向は升目の境、それ以外の方向は升目の中央に標本がある。
            FaceLayout(const LiquidGrid& grid, Axis normal) noexcept
                : NX(grid.NX + (normal == Axis::X)), NY(grid.NY + (normal == Axis::Y)), NZ(grid.NZ + (normal == Axis::Z)),
                  Offset{normal == Axis::X ? 0.0 : 0.5, normal == Axis::Y ? 0.0 : 0.5, normal == Axis::Z ? 0.0 : 0.5}
            {
            }
        };

        bool IsFiniteVector(const LiquidVector3& v) noexcept
        {
            return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
        }

        bool GatherFaces(const LiquidGrid& grid, const LiquidParticles& particles, const LiquidParticleBins& bins,
                         const LiquidParallel& parallel, FaceLayout layout, double LiquidVector3::*component,
                         const VariableArray<LiquidVector3>& affine, VariableArray<double>& velocity,
                         VariableArray<double>& weights)
        {
            Thread::Atomic<bool> bFailed{false};
            ForEachLiquidBand(parallel, velocity.size(), [&](size_t, size_t begin, size_t end)
            {
                for (size_t face = begin; face < end; ++face)
                {
                    const size_t x = face % layout.NX;
                    const size_t y = face / layout.NX % layout.NY;
                    const size_t z = face / (layout.NX * layout.NY);
                    const LiquidVector3 center{static_cast<double>(x) + layout.Offset.X,
                                               static_cast<double>(y) + layout.Offset.Y,
                                               static_cast<double>(z) + layout.Offset.Z};

                    // 山形の重みが届くのは法線方向に 2 升、それ以外に 3 升。端では領域内だけを数える。
                    const size_t beginX = x == 0 ? 0 : x - 1;
                    const size_t endX = (std::min)(grid.NX, x + (layout.NX > grid.NX ? 1 : 2));
                    const size_t endY = (std::min)(grid.NY, y + (layout.NY > grid.NY ? 1 : 2));
                    const size_t endZ = (std::min)(grid.NZ, z + (layout.NZ > grid.NZ ? 1 : 2));
                    double sum = 0.0;
                    double weightSum = 0.0;
                    for (size_t k = z == 0 ? 0 : z - 1; k < endZ; ++k)
                    {
                        for (size_t j = y == 0 ? 0 : y - 1; j < endY; ++j)
                        {
                            // X 方向に並ぶ升目の索引は連続している。まとめて読んでも升目と粒の順は変わらない。
                            const size_t row = grid.CellIndex(0, j, k);
                            const size_t first = bins.CellStart[row + beginX];
                            const size_t last = bins.CellStart[row + endX];
                            for (size_t n = first; n < last; ++n)
                            {
                                const size_t p = bins.Order[n];
                                const LiquidVector3& position = particles.Position[p];
                                const double dx = center.X - (position.X - grid.Origin.X) / grid.CellSize;
                                const double dy = center.Y - (position.Y - grid.Origin.Y) / grid.CellSize;
                                const double dz = center.Z - (position.Z - grid.Origin.Z) / grid.CellSize;
                                const double wx = 1.0 - std::abs(dx);
                                const double wy = 1.0 - std::abs(dy);
                                const double wz = 1.0 - std::abs(dz);
                                if (wx <= 0.0 || wy <= 0.0 || wz <= 0.0)
                                {
                                    continue;
                                }

                                // 重みは升目の幅を単位に求め、速度の補正にはメートルに戻した変位を使う。
                                const double weight = wx * wy * wz;
                                const LiquidVector3& slope = affine[p];
                                const double correction = slope.X * (dx * grid.CellSize) +
                                                          slope.Y * (dy * grid.CellSize) +
                                                          slope.Z * (dz * grid.CellSize);
                                sum += weight * (particles.Velocity[p].*component + correction);
                                weightSum += weight;
                            }
                        }
                    }
                    weights[face] = weightSum;
                    velocity[face] = weightSum == 0.0 ? 0.0 : sum / weightSum;
                    if (!std::isfinite(velocity[face]) || !std::isfinite(weightSum))
                    {
                        bFailed.Store(true);
                        return;
                    }
                }
            });
            return !bFailed.Load();
        }

        struct SampleInterval
        {
            size_t Low, High;
            double Fraction;
        };

        SampleInterval LocateInterval(double coordinate, size_t count) noexcept
        {
            // 標本の範囲を外れると補間値は一定。両端の標本そのものでは内側の片側微分を使う。
            if (count == 1 || coordinate < 0.0)
            {
                return {0, 0, 0.0};
            }
            const size_t last = count - 1;
            if (coordinate > static_cast<double>(last))
            {
                return {last, last, 0.0};
            }
            const size_t low = (std::min)(static_cast<size_t>(coordinate), last - 1);
            return {low, low + 1, coordinate - static_cast<double>(low)};
        }

        double BlendDifferences(double a, double b, double c, double d, double x, double y) noexcept
        {
            return (1.0 - y) * ((1.0 - x) * a + x * b) + y * ((1.0 - x) * c + x * d);
        }

        LiquidVector3 VelocityGradient(const VariableArray<double>& values, FaceLayout layout,
                                       const LiquidVector3& position, double cellSize) noexcept
        {
            const auto x = LocateInterval(position.X - layout.Offset.X, layout.NX);
            const auto y = LocateInterval(position.Y - layout.Offset.Y, layout.NY);
            const auto z = LocateInterval(position.Z - layout.Offset.Z, layout.NZ);
            const auto at = [&](size_t i, size_t j, size_t k)
            {
                return values[(k * layout.NY + j) * layout.NX + i];
            };
            const double v000 = at(x.Low, y.Low, z.Low);
            const double v100 = at(x.High, y.Low, z.Low);
            const double v010 = at(x.Low, y.High, z.Low);
            const double v110 = at(x.High, y.High, z.Low);
            const double v001 = at(x.Low, y.Low, z.High);
            const double v101 = at(x.High, y.Low, z.High);
            const double v011 = at(x.Low, y.High, z.High);
            const double v111 = at(x.High, y.High, z.High);

            // 山形の重みを 1 軸で微分すると、その軸に平行な 4 辺の差を残りの 2 軸で補間する式になる。
            const double dx = BlendDifferences(v100 - v000, v110 - v010, v101 - v001, v111 - v011, y.Fraction, z.Fraction);
            const double dy = BlendDifferences(v010 - v000, v110 - v100, v011 - v001, v111 - v101, x.Fraction, z.Fraction);
            const double dz = BlendDifferences(v001 - v000, v101 - v100, v011 - v010, v111 - v110, x.Fraction, y.Fraction);
            return {dx / cellSize, dy / cellSize, dz / cellSize};
        }

        bool TouchesFluid(const LiquidGrid& grid, Axis normal, const FaceLayout& layout, size_t face) noexcept
        {
            const size_t i = face % layout.NX;
            const size_t j = face / layout.NX % layout.NY;
            const size_t k = face / (layout.NX * layout.NY);
            const auto fluid = [&](size_t x, size_t y, size_t z)
            {
                return grid.CellType[grid.CellIndex(x, y, z)] == LiquidCellType::Fluid;
            };
            if (normal == Axis::X)
            {
                return (i > 0 && fluid(i - 1, j, k)) || (i < grid.NX && fluid(i, j, k));
            }
            if (normal == Axis::Y)
            {
                return (j > 0 && fluid(i, j - 1, k)) || (j < grid.NY && fluid(i, j, k));
            }
            return (k > 0 && fluid(i, j, k - 1)) || (k < grid.NZ && fluid(i, j, k));
        }

        bool MarkFaces(const LiquidGrid& grid, LiquidTransferWorkspace& workspace, const LiquidParallel& parallel,
                       bool bByWeight)
        {
            Thread::Atomic<bool> bFailed{false};
            const auto mark = [&](Axis normal, const VariableArray<double>& weights, VariableArray<uint8_t>& valid)
            {
                const FaceLayout layout(grid, normal);
                valid.resize(weights.size());
                ForEachLiquidBand(parallel, valid.size(), [&](size_t, size_t begin, size_t end)
                {
                    for (size_t face = begin; face < end; ++face)
                    {
                        if (bByWeight && !std::isfinite(weights[face]))
                        {
                            bFailed.Store(true);
                            return;
                        }
                        valid[face] = bByWeight ? weights[face] > 0.0 : TouchesFluid(grid, normal, layout, face);
                    }
                });
            };
            try
            {
                mark(Axis::X, grid.WeightU, workspace.ValidU);
                mark(Axis::Y, grid.WeightV, workspace.ValidV);
                mark(Axis::Z, grid.WeightW, workspace.ValidW);
            }
            catch (const std::bad_alloc&)
            {
                return false;
            }
            return !bFailed.Load();
        }

        bool ExtrapolateFaces(VariableArray<double>& velocity, FaceLayout layout, uint32_t layers,
                              VariableArray<uint8_t>& valid, VariableArray<uint8_t>& previous,
                              const LiquidParallel& parallel)
        {
            const size_t plane = layout.NX * layout.NY;
            for (uint32_t layer = 0; layer < layers; ++layer)
            {
                // 前の層で印がある面には書かないので、速度そのものは二重に持つ必要がない。
                std::copy_n(valid.begin(), valid.size(), previous.begin());
                Thread::Atomic<bool> bChanged{false};
                Thread::Atomic<bool> bFailed{false};
                ForEachLiquidBand(parallel, valid.size(), [&](size_t, size_t begin, size_t end)
                {
                    bool bExtended = false;
                    for (size_t face = begin; face < end; ++face)
                    {
                        if (previous[face])
                        {
                            if (layer == 0 && !std::isfinite(velocity[face]))
                            {
                                bFailed.Store(true);
                                return;
                            }
                            continue;
                        }

                        double sum = 0.0;
                        size_t count = 0;
                        const auto add = [&](size_t neighbor)
                        {
                            if (previous[neighbor])
                            {
                                sum += velocity[neighbor];
                                ++count;
                            }
                        };
                        const size_t i = face % layout.NX;
                        const size_t j = face / layout.NX % layout.NY;
                        const size_t k = face / plane;
                        if (i > 0)
                        {
                            add(face - 1);
                        }
                        if (i + 1 < layout.NX)
                        {
                            add(face + 1);
                        }
                        if (j > 0)
                        {
                            add(face - layout.NX);
                        }
                        if (j + 1 < layout.NY)
                        {
                            add(face + layout.NX);
                        }
                        if (k > 0)
                        {
                            add(face - plane);
                        }
                        if (k + 1 < layout.NZ)
                        {
                            add(face + plane);
                        }
                        if (count == 0)
                        {
                            continue;
                        }
                        if (!std::isfinite(sum))
                        {
                            bFailed.Store(true);
                            return;
                        }
                        velocity[face] = sum / static_cast<double>(count);
                        valid[face] = 1;
                        bExtended = true;
                    }
                    if (bExtended)
                    {
                        bChanged.Store(true);
                    }
                });
                if (bFailed.Load())
                {
                    return false;
                }
                if (!bChanged.Load())
                {
                    break;
                }
            }
            return true;
        }
    }

    void MarkLiquidCells(LiquidGrid& grid, const LiquidParticleBins& bins, const LiquidParallel& parallel)
    {
        ForEachLiquidBand(parallel, grid.CellCount(), [&](size_t, size_t begin, size_t end)
        {
            for (size_t cell = begin; cell < end; ++cell)
            {
                if (grid.CellType[cell] != LiquidCellType::Solid)
                {
                    const bool bEmpty = bins.CellStart[cell] == bins.CellStart[cell + 1];
                    grid.CellType[cell] = bEmpty ? LiquidCellType::Air : LiquidCellType::Fluid;
                }
            }
        });
    }

    bool TransferLiquidParticlesToGrid(LiquidGrid& grid, const LiquidParticles& particles,
                                       const LiquidParticleBins& bins, const LiquidParallel& parallel)
    {
        return GatherFaces(grid, particles, bins, parallel, {grid, Axis::X}, &LiquidVector3::X, particles.AffineX,
                           grid.U, grid.WeightU) &&
               GatherFaces(grid, particles, bins, parallel, {grid, Axis::Y}, &LiquidVector3::Y, particles.AffineY,
                           grid.V, grid.WeightV) &&
               GatherFaces(grid, particles, bins, parallel, {grid, Axis::Z}, &LiquidVector3::Z, particles.AffineZ,
                           grid.W, grid.WeightW);
    }

    bool MarkLiquidFacesByWeight(const LiquidGrid& grid, LiquidTransferWorkspace& workspace,
                                 const LiquidParallel& parallel)
    {
        return MarkFaces(grid, workspace, parallel, true);
    }

    bool MarkLiquidFacesByFluid(const LiquidGrid& grid, LiquidTransferWorkspace& workspace,
                                const LiquidParallel& parallel)
    {
        return MarkFaces(grid, workspace, parallel, false);
    }

    bool ExtrapolateLiquidVelocity(LiquidGrid& grid, uint32_t layers, LiquidTransferWorkspace& workspace,
                                   const LiquidParallel& parallel)
    {
        if (layers == 0)
        {
            return true;
        }
        if (workspace.ValidU.size() != grid.UCount() || workspace.ValidV.size() != grid.VCount() ||
            workspace.ValidW.size() != grid.WCount())
        {
            return false;
        }
        try
        {
            auto& previous = workspace.Previous;
            previous.resize((std::max)({grid.UCount(), grid.VCount(), grid.WCount()}));
            return ExtrapolateFaces(grid.U, {grid, Axis::X}, layers, workspace.ValidU, previous, parallel) &&
                   ExtrapolateFaces(grid.V, {grid, Axis::Y}, layers, workspace.ValidV, previous, parallel) &&
                   ExtrapolateFaces(grid.W, {grid, Axis::Z}, layers, workspace.ValidW, previous, parallel);
        }
        catch (const std::bad_alloc&)
        {
            return false;
        }
    }

    bool TransferLiquidGridToParticles(const LiquidGrid& grid, LiquidParticles& particles, const LiquidParallel& parallel)
    {
        Thread::Atomic<bool> bFailed{false};
        ForEachLiquidBand(parallel, particles.Count(), [&](size_t, size_t begin, size_t end)
        {
            for (size_t p = begin; p < end; ++p)
            {
                const LiquidVector3& position = particles.Position[p];
                const LiquidVector3 velocity = SampleLiquidVelocity(grid, position);
                if (!IsFiniteVector(velocity))
                {
                    bFailed.Store(true);
                    return;
                }
                const LiquidVector3 local{(position.X - grid.Origin.X) / grid.CellSize,
                                          (position.Y - grid.Origin.Y) / grid.CellSize,
                                          (position.Z - grid.Origin.Z) / grid.CellSize};
                const auto x = VelocityGradient(grid.U, {grid, Axis::X}, local, grid.CellSize);
                const auto y = VelocityGradient(grid.V, {grid, Axis::Y}, local, grid.CellSize);
                const auto z = VelocityGradient(grid.W, {grid, Axis::Z}, local, grid.CellSize);
                if (!IsFiniteVector(x) || !IsFiniteVector(y) || !IsFiniteVector(z))
                {
                    bFailed.Store(true);
                    return;
                }
                particles.Velocity[p] = velocity;
                particles.AffineX[p] = x;
                particles.AffineY[p] = y;
                particles.AffineZ[p] = z;
            }
        });
        return !bFailed.Load();
    }
}

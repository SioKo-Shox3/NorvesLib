/**
 * @file LiquidPressure.cpp
 * @brief 開いた面積を反映した圧力の式を、修正不完全コレスキー分解を前処理にした共役勾配法で解く。
 */

#include "Simulation/LiquidPressure.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    namespace
    {
        using Values = Container::VariableArray<double>;

        // 式を組むときと速度を直すときで、対象の面と向きをそろえる。
        // 開いた面の負側と正側の升目を渡し、圧力 0 の空気と領域外は升目の総数で表す。
        template <typename Fn>
        bool ForEachFluidFace(LiquidGrid& grid, Fn&& fn)
        {
            const size_t count = grid.CellCount();
            const auto visit = [&](size_t axis, size_t length, size_t stride, Values& velocity, const Values& open)
            {
                // 法線方向に並んだ length 層ごとに、面の配列には末尾の 1 層が余分にある。
                const size_t block = length * stride;
                size_t face = 0;
                for (size_t base = 0; base < count; base += block)
                {
                    for (size_t offset = 0; offset < block + stride; ++offset, ++face)
                    {
                        const size_t low = offset < stride ? count : base + offset - stride;
                        const size_t high = offset < block ? base + offset : count;
                        if (!std::isfinite(open[face]) || !std::isfinite(velocity[face]))
                        {
                            return false;
                        }
                        const auto left = low == count ? LiquidCellType::Air : grid.CellType[low];
                        const auto right = high == count ? LiquidCellType::Air : grid.CellType[high];
                        if (open[face] == 0.0 || left == LiquidCellType::Solid || right == LiquidCellType::Solid)
                        {
                            velocity[face] = 0.0;
                            continue;
                        }
                        const bool bLeft = left == LiquidCellType::Fluid;
                        const bool bRight = right == LiquidCellType::Fluid;
                        if (bLeft || bRight)
                        {
                            fn(axis, bLeft ? low : count, bRight ? high : count, open[face], velocity[face]);
                            if (!std::isfinite(velocity[face]))
                            {
                                return false;
                            }
                        }
                    }
                }
                return true;
            };
            return visit(0, grid.NX, 1, grid.U, grid.OpenU) &&
                   visit(1, grid.NY, grid.NX, grid.V, grid.OpenV) &&
                   visit(2, grid.NZ, grid.NX * grid.NY, grid.W, grid.OpenW);
        }

        size_t FindRoot(Container::VariableArray<size_t>& parent, size_t cell) noexcept
        {
            while (parent[cell] != cell)
            {
                parent[cell] = parent[parent[cell]];
                cell = parent[cell];
            }
            return cell;
        }

        bool BuildSystem(LiquidGrid& grid, const LiquidParallel& parallel, LiquidPressureWorkspace& work)
        {
            const size_t count = grid.CellCount();
            if (count > work.Matrix.max_size())
            {
                return false;
            }
            work.Strides[0] = 1;
            work.Strides[1] = grid.NX;
            work.Strides[2] = grid.NX * grid.NY;
            work.Matrix.resize(count);
            work.Parent.resize(count + 1);
            work.InverseDiagonal.resize(count);
            work.RightHandSide.resize(count);
            work.Residual.resize(count);
            work.Direction.resize(count);
            work.Temporary.resize(count);
            work.BandSums.resize(GetLiquidBandCount(parallel, count));

            // 空気と領域外は同じ圧力 0 の基準につなぐ。番号の大きい方を根にすれば、この基準は常に根に残る。
            for (size_t i = 0; i < count; ++i)
            {
                grid.Pressure[i] = 0.0;
                work.Matrix[i] = {};
                work.RightHandSide[i] = 0.0;
                work.Parent[i] = i;
            }
            work.Parent[count] = count;

            // 式全体に格子幅の 2 乗を掛けると、行列の係数は開口率、右辺は正味の流入速度 × 格子幅になる。
            return ForEachFluidFace(grid, [&](size_t axis, size_t low, size_t high, double open, double velocity)
            {
                const double flux = open * velocity;
                if (low != count)
                {
                    work.Matrix[low].Diagonal += open;
                    work.RightHandSide[low] -= flux;
                    if (high != count)
                    {
                        work.Matrix[low].Plus[axis] = -open;
                    }
                }
                if (high != count)
                {
                    work.Matrix[high].Diagonal += open;
                    work.RightHandSide[high] += flux;
                }
                const size_t a = FindRoot(work.Parent, low);
                const size_t b = FindRoot(work.Parent, high);
                work.Parent[(std::min)(a, b)] = (std::max)(a, b);
            });
        }

        bool BuildPreconditioner(LiquidPressureWorkspace& work, const LiquidPressureSettings& settings) noexcept
        {
            for (size_t i = 0; i < work.Matrix.size(); ++i)
            {
                const double diagonal = work.Matrix[i].Diagonal;
                // 閉じた領域では根の圧力だけを 0 に固定する。元の行は残し、収束判定にはその残差も含める。
                if (diagonal == 0.0 || work.Parent[i] == i)
                {
                    work.InverseDiagonal[i] = 0.0;
                    continue;
                }

                double pivot = diagonal;
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    if (i < work.Strides[axis])
                    {
                        continue;
                    }
                    const size_t j = i - work.Strides[axis];
                    const auto& row = work.Matrix[j];
                    const double inverse = work.InverseDiagonal[j];
                    const double entry = row.Plus[axis] * inverse;
                    // MIC(0) で捨てる他の 2 軸への結合のうち、Tau の割合を対角に移す。
                    const double other = row.Plus[(axis + 1) % 3] + row.Plus[(axis + 2) % 3];
                    pivot -= entry * (entry + settings.Tau * other * inverse);
                }
                const double threshold = settings.Sigma * diagonal;
                if (!std::isfinite(pivot) || !std::isfinite(threshold))
                {
                    return false;
                }
                if (pivot <= 0.0 || pivot < threshold)
                {
                    pivot = diagonal;
                }
                work.InverseDiagonal[i] = 1.0 / std::sqrt(pivot);
            }
            return true;
        }

        // 前進代入と後退代入では、直前までに求めた値を同じ配列から読む。
        void ApplyPreconditioner(LiquidPressureWorkspace& work) noexcept
        {
            const auto& inverse = work.InverseDiagonal;
            auto& z = work.Temporary;
            for (size_t i = 0; i < z.size(); ++i)
            {
                if (inverse[i] == 0.0)
                {
                    z[i] = 0.0;
                    continue;
                }
                double value = work.Residual[i];
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    if (i >= work.Strides[axis])
                    {
                        const size_t j = i - work.Strides[axis];
                        value -= work.Matrix[j].Plus[axis] * inverse[j] * z[j];
                    }
                }
                z[i] = value * inverse[i];
            }
            for (size_t i = z.size(); i-- > 0;)
            {
                if (inverse[i] == 0.0)
                {
                    continue;
                }
                double value = z[i];
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    const double entry = work.Matrix[i].Plus[axis];
                    if (entry != 0.0)
                    {
                        value -= entry * inverse[i] * z[i + work.Strides[axis]];
                    }
                }
                z[i] = value * inverse[i];
            }
        }

        double RowProduct(const LiquidPressureWorkspace& work, size_t i, const Values& vector) noexcept
        {
            const auto& row = work.Matrix[i];
            double value = row.Diagonal * vector[i];
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const size_t stride = work.Strides[axis];
                if (i >= stride)
                {
                    const size_t j = i - stride;
                    value += work.Matrix[j].Plus[axis] * vector[j];
                }
                if (row.Plus[axis] != 0.0)
                {
                    value += row.Plus[axis] * vector[i + stride];
                }
            }
            return value;
        }

        // 帯内と帯間の両方で加算順を固定し、ワーカーの実行順による丸めの違いを防ぐ。
        template <typename Fn>
        double SumProducts(const LiquidParallel& parallel, Values& sums, size_t count, Fn&& product)
        {
            ForEachLiquidBand(parallel, count, [&](size_t band, size_t begin, size_t end)
            {
                double sum = 0.0;
                for (size_t i = begin; i < end; ++i)
                {
                    sum += product(i);
                }
                sums[band] = sum;
            });
            double total = 0.0;
            for (double sum : sums)
            {
                total += sum;
            }
            return total;
        }

        double MaxAbs(const Values& values) noexcept
        {
            double maximum = 0.0;
            for (double value : values)
            {
                if (!std::isfinite(value))
                {
                    return value;
                }
                maximum = (std::max)(maximum, std::abs(value));
            }
            return maximum;
        }

        bool Solve(LiquidGrid& grid, const LiquidPressureSettings& settings, const LiquidParallel& parallel,
                   LiquidPressureWorkspace& work, LiquidPressureResult& result)
        {
            const size_t count = grid.CellCount();
            for (size_t i = 0; i < count; ++i)
            {
                work.RightHandSide[i] *= grid.CellSize;
                work.Residual[i] = work.RightHandSide[i];
            }
            const double norm = MaxAbs(work.RightHandSide);
            if (!std::isfinite(norm))
            {
                return false;
            }
            if (norm == 0.0)
            {
                return true;
            }
            if (!BuildPreconditioner(work, settings))
            {
                return false;
            }

            double previous = 0.0;
            result.Residual = 1.0;
            while (result.Iterations < settings.MaxIterations && result.Residual > settings.Tolerance)
            {
                ApplyPreconditioner(work);
                const double rho = SumProducts(parallel, work.BandSums, count, [&](size_t i)
                {
                    return work.Residual[i] * work.Temporary[i];
                });
                if (!std::isfinite(rho))
                {
                    return false;
                }
                if (rho <= 0.0)
                {
                    break;
                }
                const double beta = previous == 0.0 ? 0.0 : rho / previous;
                if (!std::isfinite(beta))
                {
                    return false;
                }
                ForEachLiquidBand(parallel, count, [&](size_t, size_t begin, size_t end)
                {
                    for (size_t i = begin; i < end; ++i)
                    {
                        work.Direction[i] = previous == 0.0 ? work.Temporary[i]
                                                            : work.Temporary[i] + beta * work.Direction[i];
                    }
                });
                const double denominator = SumProducts(parallel, work.BandSums, count, [&](size_t i)
                {
                    work.Temporary[i] = RowProduct(work, i, work.Direction);
                    return work.Direction[i] * work.Temporary[i];
                });
                if (!std::isfinite(denominator))
                {
                    return false;
                }
                if (denominator <= 0.0)
                {
                    break;
                }

                const double alpha = rho / denominator;
                if (!std::isfinite(alpha))
                {
                    return false;
                }
                ForEachLiquidBand(parallel, count, [&](size_t, size_t begin, size_t end)
                {
                    for (size_t i = begin; i < end; ++i)
                    {
                        grid.Pressure[i] += alpha * work.Direction[i];
                        work.Residual[i] -= alpha * work.Temporary[i];
                    }
                });
                ++result.Iterations;
                previous = rho;
                result.Residual = MaxAbs(work.Residual) / norm;
                if (!std::isfinite(result.Residual))
                {
                    return false;
                }
                if (result.Residual <= settings.Tolerance || result.Iterations == settings.MaxIterations)
                {
                    // 報告する残差は元の式で求める。丸め誤差で許容値を超えていれば、この残差から再開する。
                    for (size_t i = 0; i < count; ++i)
                    {
                        work.Residual[i] = work.RightHandSide[i] - RowProduct(work, i, grid.Pressure);
                    }
                    result.Residual = MaxAbs(work.Residual) / norm;
                    if (!std::isfinite(result.Residual))
                    {
                        return false;
                    }
                    previous = 0.0;
                }
            }
            result.bConverged = result.Residual <= settings.Tolerance;
            return std::isfinite(MaxAbs(grid.Pressure));
        }

        bool CorrectVelocity(LiquidGrid& grid)
        {
            const size_t count = grid.CellCount();
            return ForEachFluidFace(grid, [&](size_t, size_t low, size_t high, double, double& velocity)
            {
                // 面積は流量にだけ掛ける。面そのものの速度からは圧力勾配をそのまま引く。
                const double left = low == count ? 0.0 : grid.Pressure[low];
                const double right = high == count ? 0.0 : grid.Pressure[high];
                velocity -= (right - left) / grid.CellSize;
            });
        }
    }

    LiquidPressureResult ProjectLiquidVelocity(LiquidGrid& grid, const LiquidPressureSettings& settings,
                                               const LiquidParallel& parallel, LiquidPressureWorkspace& workspace)
    {
        LiquidPressureResult result;
        try
        {
            if (std::isfinite(grid.CellSize) && grid.CellSize > 0.0 && std::isfinite(settings.Tolerance) &&
                std::isfinite(settings.Tau) && std::isfinite(settings.Sigma) &&
                BuildSystem(grid, parallel, workspace) && Solve(grid, settings, parallel, workspace, result) &&
                CorrectVelocity(grid))
            {
                return result;
            }
        }
        catch (const std::bad_alloc&)
        {
            // 作業用配列のほか、帯の並列実行での確保失敗も同じ結果で返す。
        }
        return {result.Iterations, 0.0, false, true};
    }
}

#pragma once

/**
 * @file LiquidGrid.h
 * @brief 液体の格子と粒を保持し、升目ごとの粒の参照と帯ごとの計算を支える。
 */

#include "Simulation/LiquidSolver.h"
#include "Container/VariableArray.h"
#include "Thread/JobSystem.h"

#include <algorithm>

namespace NorvesLib::Core::Simulation::LiquidDetail
{
    enum class LiquidCellType : uint8_t
    {
        Air,
        Fluid,
        Solid
    };

    /// X 方向を連続させ、面の法線方向だけ升目より 1 個多く値を持つ。
    struct LiquidGrid
    {
        size_t NX = 0;
        size_t NY = 0;
        size_t NZ = 0;
        double CellSize = 0.0;
        LiquidVector3 Origin;
        LiquidBoundaryType Boundaries[6]{};

        // X、Y、Z に垂直な面の中心で、その軸に沿った速度（m/s）を持つ。
        Container::VariableArray<double> U;
        Container::VariableArray<double> V;
        Container::VariableArray<double> W;

        // 粒から集めた重みの合計。0 はその面に粒の値が届いていないことを表す。
        Container::VariableArray<double> WeightU;
        Container::VariableArray<double> WeightV;
        Container::VariableArray<double> WeightW;

        // 面の開いた割合 [0, 1]。境界と遮る物を反映すると、壁は 0、開いた境は遮る物だけで決まる。
        Container::VariableArray<double> OpenU;
        Container::VariableArray<double> OpenV;
        Container::VariableArray<double> OpenW;

        Container::VariableArray<double> SolidDistance; // 各節点から遮る物までの符号付き距離（m）。
        Container::VariableArray<LiquidCellType> CellType;
        Container::VariableArray<double> Pressure; // 升目ごとに、圧力に時間刻みを掛けて密度で割った値を持つ。

        [[nodiscard]] size_t CellIndex(size_t i, size_t j, size_t k) const noexcept
        {
            return (k * NY + j) * NX + i;
        }

        [[nodiscard]] size_t UIndex(size_t i, size_t j, size_t k) const noexcept
        {
            return (k * NY + j) * (NX + 1) + i;
        }

        [[nodiscard]] size_t VIndex(size_t i, size_t j, size_t k) const noexcept
        {
            return (k * (NY + 1) + j) * NX + i;
        }

        [[nodiscard]] size_t WIndex(size_t i, size_t j, size_t k) const noexcept
        {
            return (k * NY + j) * NX + i;
        }

        [[nodiscard]] size_t NodeIndex(size_t i, size_t j, size_t k) const noexcept
        {
            return (k * (NY + 1) + j) * (NX + 1) + i;
        }

        [[nodiscard]] size_t CellCount() const noexcept
        {
            return NX * NY * NZ;
        }

        [[nodiscard]] size_t UCount() const noexcept
        {
            return (NX + 1) * NY * NZ;
        }

        [[nodiscard]] size_t VCount() const noexcept
        {
            return NX * (NY + 1) * NZ;
        }

        [[nodiscard]] size_t WCount() const noexcept
        {
            return NX * NY * (NZ + 1);
        }

        [[nodiscard]] size_t NodeCount() const noexcept
        {
            return NX == 0 ? 0 : (NX + 1) * (NY + 1) * (NZ + 1);
        }

        /// 全ての面を開いた状態で確保する。失敗したときは元の格子を保つ。
        [[nodiscard]] bool Resize(const LiquidSolverConfig& config) noexcept;
    };

    struct LiquidParticles
    {
        Container::VariableArray<LiquidVector3> Position;
        Container::VariableArray<LiquidVector3> Velocity;

        // APIC の行列の各行。速度の各成分が位置に応じてどう変わるかを表す。
        Container::VariableArray<LiquidVector3> AffineX;
        Container::VariableArray<LiquidVector3> AffineY;
        Container::VariableArray<LiquidVector3> AffineZ;

        [[nodiscard]] size_t Count() const noexcept
        {
            return Position.size();
        }

        /// 傾きを省略した粒は周囲にも同じ速度を渡す。
        [[nodiscard]] bool Append(LiquidVector3 position, LiquidVector3 velocity, LiquidVector3 affineX = {},
                                  LiquidVector3 affineY = {}, LiquidVector3 affineZ = {}) noexcept;

        /// 残す粒の番号を重複のない昇順で渡す。番号が不正なら粒を変更しない。
        [[nodiscard]] bool Compact(Container::Span<const uint32_t> keep) noexcept;
    };

    /// 升目 c に属する元の粒の番号を Order の [CellStart[c], CellStart[c + 1]) に昇順で並べる。
    struct LiquidParticleBins
    {
        Container::VariableArray<uint32_t> CellStart;
        Container::VariableArray<uint32_t> Order;
    };

    [[nodiscard]] bool BuildLiquidParticleBins(const LiquidGrid& grid, const LiquidParticles& particles,
                                               LiquidParticleBins& bins);

    struct LiquidParallel
    {
        Thread::JobSystem* Jobs = nullptr;
        size_t BandSize = 0;

        [[nodiscard]] size_t GetBandSize() const noexcept
        {
            constexpr size_t DefaultBandSize = 1024; // 帯の大きさは仮に 1024 要素とする。
            return BandSize == 0 ? DefaultBandSize : BandSize;
        }
    };

    [[nodiscard]] inline size_t GetLiquidBandCount(const LiquidParallel& parallel, size_t count) noexcept
    {
        return count == 0 ? 0 : 1 + (count - 1) / parallel.GetBandSize();
    }

    /// 各帯は独立に処理する。部分和を帯番号の順に足せば、ワーカーの数や実行順で丸めが変わらない。
    template <typename Fn>
    void ForEachLiquidBand(const LiquidParallel& parallel, size_t count, Fn&& fn)
    {
        const size_t bandSize = parallel.GetBandSize();
        const size_t bandCount = GetLiquidBandCount(parallel, count);
        const auto run = [&](size_t band)
        {
            const size_t begin = band * bandSize;
            fn(band, begin, begin + (std::min)(bandSize, count - begin));
        };
        if (parallel.Jobs)
        {
            parallel.Jobs->ParallelFor(bandCount, 1, run);
        }
        else
        {
            for (size_t band = 0; band < bandCount; ++band)
            {
                run(band);
            }
        }
    }

    /// 面の中心にある各成分を三線形補間する。各軸の標本の範囲を外れたら端の値を使う。
    [[nodiscard]] LiquidVector3 SampleLiquidVelocity(const LiquidGrid& grid, const LiquidVector3& position) noexcept;

    /// 節点の距離を三線形補間する。
    [[nodiscard]] double SampleLiquidSolidDistance(const LiquidGrid& grid, const LiquidVector3& position) noexcept;

    /// 補間した距離を位置で微分する。勾配がほぼ 0 で向きが決まらないときは +Y を返す。
    [[nodiscard]] LiquidVector3 SampleLiquidSolidGradient(const LiquidGrid& grid, const LiquidVector3& position) noexcept;

    /// 有限の位置を指定する。領域の外にある位置は端の升目に入れる。
    void LocateLiquidCell(const LiquidGrid& grid, const LiquidVector3& position, size_t& i, size_t& j, size_t& k) noexcept;
}

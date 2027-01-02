/**
 * @file LiquidSolverStep.cpp
 * @brief 粒と格子を介して液体を 1 歩ずつ動かし、指定された時間までの結果をまとめる。
 */

#include "Simulation/LiquidSolver.h"
#include "Simulation/LiquidSolverState.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace NorvesLib::Core::Simulation
{
    namespace
    {
        using LiquidDetail::LiquidGrid;
        using LiquidDetail::LiquidParallel;
        using LiquidDetail::LiquidParticles;
        using LiquidDetail::LiquidSolverState;

        bool IsFinite(const LiquidVector3& v) noexcept
        {
            return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
        }

        bool ParticlesAreFinite(const LiquidParticles& particles) noexcept
        {
            for (size_t i = 0; i < particles.Count(); ++i)
            {
                if (!IsFinite(particles.Position[i]) || !IsFinite(particles.Velocity[i]) ||
                    !IsFinite(particles.AffineX[i]) || !IsFinite(particles.AffineY[i]) || !IsFinite(particles.AffineZ[i]))
                {
                    return false;
                }
            }
            return true;
        }

        LiquidResult RebuildBins(LiquidSolverState& state)
        {
            if (BuildLiquidParticleBins(state.Grid, state.Particles, state.Bins))
            {
                return LiquidResult::Success;
            }
            // 索引の両配列を確保してから座標を升目に変換する。
            return state.Bins.Order.size() == state.Particles.Count() &&
                   state.Bins.CellStart.size() == state.Grid.CellCount() + 1
                       ? LiquidResult::NumericalFailure : LiquidResult::AllocationFailed;
        }

        // Step を個別に呼ぶときも Advance の中でも、失われた下位桁を次の加算で補う。
        double AddTime(double time, double dt, double& correction) noexcept
        {
            const double increment = dt - correction;
            const double sum = time + increment;
            correction = (sum - time) - increment;
            return sum;
        }

        const LiquidSource* FindNextSource(const LiquidSolverState& state) noexcept
        {
            const LiquidSource* next = nullptr;
            for (size_t i = 0; i < state.Sources.size(); ++i)
            {
                const auto& source = state.Sources[i];
                if (source.StartTime <= state.ElapsedTime || (next && source.StartTime >= next->StartTime))
                {
                    continue;
                }
                if (source.Mode == LiquidSourceMode::Once ? state.SourceFired[i] == 0 : source.EndTime > source.StartTime)
                {
                    next = &source;
                }
            }
            return next;
        }

        bool ChooseTimeStep(const LiquidSolverState& state, double limit, bool bSplitLast, double& dt) noexcept
        {
            const auto& config = state.Config;
            dt = (std::min)(limit, config.MaxTimeStep);
            if (state.Particles.Count() != 0)
            {
                double speed = 0.0;
                for (const auto& v : state.Particles.Velocity)
                {
                    if (!IsFinite(v))
                    {
                        return false;
                    }
                    speed = (std::max)({speed, std::abs(v.X), std::abs(v.Y), std::abs(v.Z)});
                }
                // 重力で 1 升分を進む間の速度の増加を見込み、静止からの落下にも上限を設ける。
                const auto& g = config.Gravity;
                speed += std::sqrt(config.CellSize * std::hypot(g.X, g.Y, g.Z));
                if (!std::isfinite(speed))
                {
                    return false;
                }
                if (speed > 0.0)
                {
                    const double cfl = config.CflNumber * config.CellSize / speed;
                    if (!std::isfinite(cfl))
                    {
                        return false;
                    }
                    dt = (std::min)(dt, (std::max)(config.MinTimeStep, cfl));
                }
            }
            // Advance だけは、次の歩に半歩未満の端数を残すとき、今回の上限を残りの半分にする。
            if (bSplitLast && limit > dt && limit - dt < 0.5 * dt)
            {
                dt = 0.5 * limit;
            }
            return dt > 0.0;
        }

        bool ApplyGravity(Container::Span<double> velocity, Container::Span<const double> weights, double delta) noexcept
        {
            if (!std::isfinite(delta))
            {
                return false;
            }
            for (size_t face = 0; face < velocity.size(); ++face)
            {
                if (weights[face] > 0.0)
                {
                    velocity[face] += delta;
                    if (!std::isfinite(velocity[face]))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        LiquidResult ExtendVelocity(LiquidSolverState& state, const LiquidParallel& parallel, bool bByWeight)
        {
            auto& grid = state.Grid;
            auto& work = state.Transfer;
            const auto layers = state.Config.ExtrapolationLayers;
            const auto mark = bByWeight ? LiquidDetail::MarkLiquidFacesByWeight : LiquidDetail::MarkLiquidFacesByFluid;
            // 重みの有限性は粒から面へ集めるときに検査済み。
            if (!mark(grid, work, parallel))
            {
                return LiquidResult::AllocationFailed;
            }
            if (ExtrapolateLiquidVelocity(grid, layers, work, parallel))
            {
                return LiquidResult::Success;
            }

            // 延長は数値異常と確保失敗を同じ値で返す。起点は上書きされないので、印を戻し、
            // 同じ帯を確保の要らない直列でたどれば、並列実行の確保失敗だけを区別できる。
            const LiquidParallel serial{nullptr, parallel.BandSize};
            if (work.Previous.empty() ||
                (parallel.Jobs && mark(grid, work, serial) && ExtrapolateLiquidVelocity(grid, layers, work, serial)))
            {
                return LiquidResult::AllocationFailed;
            }
            return LiquidResult::NumericalFailure;
        }

        LiquidResult ProjectVelocity(LiquidSolverState& state, const LiquidParallel& parallel, LiquidStepResult& result)
        {
            const auto& config = state.Config;
            const LiquidDetail::LiquidPressureSettings settings{config.PressureTolerance, config.PressureMaxIterations,
                                                               config.PreconditionerTau, config.PreconditionerSigma};
            auto& work = state.Pressure;
            const auto pressure = ProjectLiquidVelocity(state.Grid, settings, parallel, work);
            if (pressure.bFailed)
            {
                // BandSums は最後に確保する。並列に解く間、開いた面の速度はまだ補正されていない。
                // 同じ帯幅で直列なら解ける場合も確保失敗とし、診断用の結果で歩を続けない。
                const LiquidParallel serial{nullptr, parallel.BandSize};
                if (work.BandSums.empty() ||
                    (parallel.Jobs && !ProjectLiquidVelocity(state.Grid, settings, serial, work).bFailed))
                {
                    return LiquidResult::AllocationFailed;
                }
                return LiquidResult::NumericalFailure;
            }
            result.PressureIterations = pressure.Iterations;
            result.PressureResidual = pressure.Residual;
            result.bPressureConverged = pressure.bConverged;
            return std::isfinite(pressure.Residual) ? LiquidResult::Success : LiquidResult::NumericalFailure;
        }

        LiquidResult UpdateVelocity(LiquidSolverState& state, const LiquidParallel& parallel, double dt, LiquidStepResult& result)
        {
            auto& grid = state.Grid;
            MarkLiquidCells(grid, state.Bins, parallel);
            const auto& g = state.Config.Gravity;
            if (!TransferLiquidParticlesToGrid(grid, state.Particles, state.Bins, parallel) ||
                !ApplyGravity(grid.U, grid.WeightU, g.X * dt) || !ApplyGravity(grid.V, grid.WeightV, g.Y * dt) ||
                !ApplyGravity(grid.W, grid.WeightW, g.Z * dt))
            {
                return LiquidResult::NumericalFailure;
            }

            // 圧力の式が粒の届かない面を静止とみなさないよう、先に重みのある面から延ばす。
            LiquidResult status = ExtendVelocity(state, parallel, true);
            if (status != LiquidResult::Success)
            {
                return status;
            }
            status = ProjectVelocity(state, parallel, result);
            if (status != LiquidResult::Success)
            {
                return status;
            }
            // 補正後は液体に接する面の値だけを使い、粒が進む先まで延ばし直す。
            status = ExtendVelocity(state, parallel, false);
            if (status != LiquidResult::Success)
            {
                return status;
            }
            return TransferLiquidGridToParticles(grid, state.Particles, parallel)
                       ? LiquidResult::Success : LiquidResult::NumericalFailure;
        }

        LiquidVector3 Offset(const LiquidVector3& point, const LiquidVector3& direction, double scale) noexcept
        {
            return {point.X + scale * direction.X, point.Y + scale * direction.Y, point.Z + scale * direction.Z};
        }

        void ApplyWalls(const LiquidGrid& grid, LiquidFace lowFace, double low, double high,
                        double& position, double& velocity) noexcept
        {
            constexpr double WallInset = 1.0e-3; // 壁に戻した粒を境から離す仮の割合（升目の幅に対して）。
            const size_t face = static_cast<size_t>(lowFace);
            if (position < low && grid.Boundaries[face] == LiquidBoundaryType::Wall)
            {
                position = low + grid.CellSize * WallInset;
                velocity = (std::max)(velocity, 0.0);
            }
            if (position > high && grid.Boundaries[face + 1] == LiquidBoundaryType::Wall)
            {
                position = high - grid.CellSize * WallInset;
                velocity = (std::min)(velocity, 0.0);
            }
        }

        bool ResolveContact(const LiquidGrid& grid, const LiquidVector3& high, const LiquidVector3& previous,
                            LiquidVector3& p, LiquidVector3& v) noexcept
        {
            constexpr size_t MaxCorrections = 8; // 壁と遮る物の間で押し戻し合う場合の仮の上限。
            constexpr double Clearance = 1.0e-8; // 丸めで内側に戻るのを防ぐ仮の隙間（升目の幅に対する割合）。
            const auto& low = grid.Origin;
            for (size_t n = 0; n < MaxCorrections; ++n)
            {
                const double distance = SampleLiquidSolidDistance(grid, p);
                if (!std::isfinite(distance))
                {
                    return false;
                }
                if (distance < 0.0)
                {
                    const auto gradient = SampleLiquidSolidGradient(grid, p);
                    const double length = std::hypot(gradient.X, gradient.Y, gradient.Z);
                    if (!std::isfinite(length) || length <= 0.0)
                    {
                        return false;
                    }
                    const LiquidVector3 normal{gradient.X / length, gradient.Y / length, gradient.Z / length};
                    // まず距離だけ押し出す。補間した距離がまだ負なら、勾配の長さから残りの変位を求める。
                    const double depth = n == 0 ? -distance : -distance / length;
                    p = Offset(p, normal, depth + grid.CellSize * Clearance);
                    const double speed = v.X * normal.X + v.Y * normal.Y + v.Z * normal.Z;
                    if (!std::isfinite(speed) || !IsFinite(p))
                    {
                        return false;
                    }
                    if (speed < 0.0)
                    {
                        v = Offset(v, normal, -speed);
                        if (!IsFinite(v))
                        {
                            return false;
                        }
                    }
                }
                const auto beforeWalls = p;
                ApplyWalls(grid, LiquidFace::MinX, low.X, high.X, p.X, v.X);
                ApplyWalls(grid, LiquidFace::MinY, low.Y, high.Y, p.Y, v.Y);
                ApplyWalls(grid, LiquidFace::MinZ, low.Z, high.Z, p.Z, v.Z);
                if (distance >= 0.0 && p.X == beforeWalls.X && p.Y == beforeWalls.Y && p.Z == beforeWalls.Z)
                {
                    return true;
                }
            }
            // 狭い隙間で押し出しが終わらなければ、移動前の位置がまだ空いているときだけそこに戻す。
            p = previous;
            const double distance = SampleLiquidSolidDistance(grid, p);
            return std::isfinite(distance) && distance >= 0.0;
        }

        bool MoveParticles(LiquidSolverState& state, const LiquidParallel& parallel, double dt, size_t& outflow)
        {
            const auto& grid = state.Grid;
            auto& particles = state.Particles;
            const auto& low = grid.Origin;
            const LiquidVector3 high{low.X + grid.CellSize * static_cast<double>(grid.NX),
                                     low.Y + grid.CellSize * static_cast<double>(grid.NY),
                                     low.Z + grid.CellSize * static_cast<double>(grid.NZ)};
            Thread::Atomic<bool> bFailed{false};
            ForEachLiquidBand(parallel, particles.Count(), [&](size_t, size_t begin, size_t end)
            {
                for (size_t i = begin; i < end; ++i)
                {
                    auto& p = particles.Position[i];
                    auto& v = particles.Velocity[i];
                    // 最初の速度は面から粒へ戻したばかりなので、中点でだけ格子を読み直す。
                    const auto previous = p;
                    const auto middle = Offset(p, v, 0.5 * dt);
                    p = Offset(p, SampleLiquidVelocity(grid, middle), dt);
                    if (!ResolveContact(grid, high, previous, p, v))
                    {
                        bFailed.Store(true);
                        return;
                    }
                }
            });
            if (bFailed.Load())
            {
                return false;
            }

            // 壁を直した後に領域外に残る粒は、開いた境から出たもの。古い索引に残す番号を昇順で書く。
            auto& keep = state.Bins.Order;
            size_t count = 0;
            for (size_t i = 0; i < particles.Count(); ++i)
            {
                const auto& p = particles.Position[i];
                if (p.X >= low.X && p.X <= high.X && p.Y >= low.Y && p.Y <= high.Y && p.Z >= low.Z && p.Z <= high.Z)
                {
                    keep[count++] = static_cast<uint32_t>(i);
                }
            }
            outflow = particles.Count() - count;
            return outflow == 0 || particles.Compact({keep.data(), count});
        }

        struct StepLimit
        {
            double Duration;
            const LiquidSource* NextSource;
            bool bSplitLast;
        };

        LiquidResult SimulateStep(LiquidSolverState& state, const StepLimit& limit, LiquidStepResult& result)
        {
            const auto& config = state.Config;
            const LiquidParallel parallel{config.Jobs, config.BandSize};
            const LiquidDetail::LiquidSeedingSettings settings{config.ParticlesPerCellAxis, config.MinParticlesPerCell,
                                                              config.MaxParticlesPerCell, config.MaxParticleCount, config.Seed};
            LiquidResult status = RebuildBins(state);
            if (status != LiquidResult::Success)
            {
                return status;
            }
            auto& particles = state.Particles;
            const auto emitted = EmitLiquidSources(state.Sources, state.SourceFired, state.ElapsedTime, state.StepIndex,
                                                   state.Grid, state.Bins, particles, settings, state.Seeding);
            result.EmittedCount = emitted.Added;
            result.DroppedCount = emitted.Dropped;
            if (emitted.bFailed)
            {
                return state.Seeding.bNumericalFailure ? LiquidResult::NumericalFailure : LiquidResult::AllocationFailed;
            }
            if (emitted.Added != 0)
            {
                status = RebuildBins(state);
                if (status != LiquidResult::Success)
                {
                    return status;
                }
            }

            // 放出は歩の初めに判定するので、次の源が始まる時刻をまたがない。
            const auto* next = limit.NextSource;
            const double untilStart = next ? next->StartTime - state.ElapsedTime : limit.Duration;
            double dt;
            if (!ChooseTimeStep(state, (std::min)(limit.Duration, untilStart), limit.bSplitLast, dt))
            {
                return LiquidResult::NumericalFailure;
            }
            double correction = state.TimeCorrection;
            double elapsed = AddTime(state.ElapsedTime, dt, correction);
            if (!std::isfinite(elapsed))
            {
                return LiquidResult::NumericalFailure;
            }
            // 加算の丸めだけで開始時刻に届いた場合も、次の歩に補正を持ち越さない。
            if (next && (dt == untilStart || elapsed >= next->StartTime))
            {
                elapsed = next->StartTime;
                correction = 0.0;
            }
            if (particles.Count() != 0)
            {
                status = UpdateVelocity(state, parallel, dt, result);
                if (status != LiquidResult::Success)
                {
                    return status;
                }
                if (!MoveParticles(state, parallel, dt, result.OutflowCount))
                {
                    return LiquidResult::NumericalFailure;
                }
                status = RebuildBins(state);
                if (status != LiquidResult::Success)
                {
                    return status;
                }
                MarkLiquidCells(state.Grid, state.Bins, parallel);
                const auto balanced = BalanceLiquidParticles(state.Grid, state.Bins, particles, state.StepIndex,
                                                             settings, state.Seeding);
                result.ReseedAddedCount = balanced.Added;
                result.ReseedRemovedCount = balanced.Removed;
                result.DroppedCount += balanced.Dropped;
                if (balanced.bFailed)
                {
                    return state.Seeding.bNumericalFailure ? LiquidResult::NumericalFailure : LiquidResult::AllocationFailed;
                }
                if (!ParticlesAreFinite(particles))
                {
                    return LiquidResult::NumericalFailure;
                }
            }

            state.ElapsedTime = elapsed;
            state.TimeCorrection = correction;
            ++state.StepIndex;
            result.TimeStep = dt;
            result.StepCount = 1;
            return LiquidResult::Success;
        }

        LiquidStepResult StepOnce(LiquidSolverState& state, const StepLimit& limit) noexcept
        {
            LiquidStepResult result;
            try
            {
                result.Result = SimulateStep(state, limit, result);
            }
            catch (const std::bad_alloc&)
            {
                result.Result = LiquidResult::AllocationFailed;
            }
            catch (...)
            {
                // 帯の実行中の例外は呼び手で投げ直される。書きかけの格子で計算を再開しない。
                result.Result = LiquidResult::NumericalFailure;
            }
            // 確保失敗でも放出などは取り消せない。この歩だけ原因を返し、次からは再初期化を求める。
            state.bFailed = result.Result != LiquidResult::Success;
            result.ParticleCount = state.Particles.Count();
            return result;
        }
    }

    LiquidStepResult LiquidSolver::Step(double maxTimeStep)
    {
        if (!IsInitialized())
        {
            return {LiquidResult::NotInitialized};
        }
        if (m_State->bFailed)
        {
            return {LiquidResult::NumericalFailure};
        }
        if (!std::isfinite(maxTimeStep) || maxTimeStep <= 0.0)
        {
            return {LiquidResult::InvalidTimeStep};
        }
        return StepOnce(*m_State, {maxTimeStep, FindNextSource(*m_State), false});
    }

    LiquidStepResult LiquidSolver::Advance(double duration)
    {
        if (!std::isfinite(duration) || duration <= 0.0)
        {
            return {LiquidResult::InvalidTimeStep};
        }
        if (!IsInitialized())
        {
            return {LiquidResult::NotInitialized};
        }
        if (m_State->bFailed)
        {
            return {LiquidResult::NumericalFailure};
        }

        LiquidStepResult total;
        const double begin = m_State->ElapsedTime;
        const double end = begin + duration;
        if (!std::isfinite(end))
        {
            m_State->bFailed = true;
            return {LiquidResult::NumericalFailure};
        }
        // 開始時刻に合わせた後は、刻みの合計と実際の時刻に丸めの差が出る。
        // 区切りのある区間だけ、実際の時刻から残りを求める。
        const auto* source = FindNextSource(*m_State);
        const bool bHasStart = source && source->StartTime <= end;
        const double target = bHasStart ? end : duration;
        double time = bHasStart ? begin : 0.0;
        double correction = 0.0;
        while (time < target)
        {
            const double remaining = target - time;
            const auto step = StepOnce(*m_State, {remaining, source, true});
            total.Result = step.Result;
            total.ParticleCount = step.ParticleCount;
            total.EmittedCount += step.EmittedCount;
            total.OutflowCount += step.OutflowCount;
            total.ReseedAddedCount += step.ReseedAddedCount;
            total.ReseedRemovedCount += step.ReseedRemovedCount;
            total.DroppedCount += step.DroppedCount;
            total.PressureIterations = (std::max)(total.PressureIterations, step.PressureIterations);
            total.PressureResidual = (std::max)(total.PressureResidual, step.PressureResidual);
            total.bPressureConverged = total.bPressureConverged && step.bPressureConverged;
            if (step.Result != LiquidResult::Success)
            {
                return total;
            }
            ++total.StepCount;
            const double next = bHasStart ? m_State->ElapsedTime : AddTime(time, step.TimeStep, correction);
            // 残りと刻みが丸めで等しくても、終端の直前にある開始時刻からもう 1 歩進める。
            if (next >= target || (step.TimeStep == remaining && (!source || source->StartTime >= end)))
            {
                total.TimeStep = duration;
                // 指定区間の終端を優先する。時刻を合わせ直したときは以前の補正を持ち越さない。
                if (m_State->ElapsedTime != end)
                {
                    m_State->ElapsedTime = end;
                    m_State->TimeCorrection = 0.0;
                }
                break;
            }
            if (next <= time)
            {
                // 残り時間の基準が進まなければ、同じ歩を繰り返さない。
                m_State->bFailed = true;
                total.Result = LiquidResult::NumericalFailure;
                return total;
            }
            time = next;
            total.TimeStep = bHasStart ? time - begin : time;
            if (source && m_State->ElapsedTime == source->StartTime)
            {
                source = FindNextSource(*m_State);
            }
        }
        return total;
    }
}

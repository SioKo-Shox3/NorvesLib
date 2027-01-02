/**
 * @file LiquidSurfaceField.cpp
 * @brief 粒の重み付き平均位置から液面を求め、孤立した粒を平滑化の後に戻す。
 */

#include "LiquidSurfaceField.h"

#include "Thread/JobSystem.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using Core::Simulation::LiquidVector3;

        bool IsFinite(const LiquidVector3& v)
        {
            return std::isfinite(v.X) && std::isfinite(v.Y) && std::isfinite(v.Z);
        }

        constexpr double FloatMax = (std::numeric_limits<float>::max)();

        template <typename Fn>
        void ForEach(Thread::JobSystem* jobs, size_t count, size_t grain, const Fn& fn)
        {
            if (jobs)
            {
                jobs->ParallelFor(count, grain, fn);
            }
            else
            {
                for (size_t i = 0; i < count; ++i)
                {
                    fn(i);
                }
            }
        }

        // 標本番号で計算し、最後にだけメートルに戻す。切り出し位置を変えても格子の位相を保つ。
        bool FitAxis(double low, double high, double origin, double dx, double margin,
                     double& first, size_t& count, float& start, AnsiString& error)
        {
            // 整数倍の平行移動で割り算の丸めだけが変わっても、余白を 1 列増減させない。
            const auto snap = [](double value)
            {
                const double integer = std::round(value);
                const double tolerance = 8.0 * std::numeric_limits<double>::epsilon() * (std::max)(1.0, std::abs(value));
                return std::abs(integer - value) <= tolerance ? integer : value;
            };
            first = std::floor(snap((low - origin) / dx)) - margin;
            const double last = std::ceil(snap((high - origin) / dx)) + margin;
            if (!(std::abs(first) < 0x1p52 && std::abs(last) < 0x1p52) || last - first >= UINT32_MAX)
            {
                error = "液面の標本番号が表せる範囲を超えています。";
                return false;
            }
            count = static_cast<size_t>(last - first) + 1;
            const double begin = origin + first * dx;
            const double end = origin + last * dx;
            if (!(std::abs(begin) <= FloatMax && std::abs(end) <= FloatMax)
                || (std::max)(std::abs(begin), std::abs(end)) * std::numeric_limits<float>::epsilon() >= dx)
            {
                error = "液面の格子の座標が大きすぎて隣の標本を区別できません。";
                return false;
            }
            start = static_cast<float>(begin);
            return true;
        }

        struct Particle
        {
            LiquidVector3 Position;
            LiquidVector3 Velocity;
            double SplashRadius = 0.0;
        };

        struct Bins
        {
            size_t Width;
            size_t Height;
            size_t Depth;
            size_t Step;
            VariableArray<size_t> Start;
            VariableArray<Particle> Particles;

            size_t Index(size_t x, size_t y, size_t z) const
            {
                return (z * Height + y) * Width + x;
            }

            size_t Cell(double x) const
            {
                return static_cast<size_t>(x) / Step;
            }

            // x 方向に連続した升目はまとめてたどる。升目内は入力順を保つ。
            template <typename Fn>
            void Visit(size_t x0, size_t x1, size_t y, size_t z, size_t reach, const Fn& fn) const
            {
                const size_t left = x0 - (std::min)(x0, reach);
                const size_t right = (std::min)(Width, x1 + reach + 1);
                for (size_t k = z - (std::min)(z, reach); k < (std::min)(Depth, z + reach + 1); ++k)
                {
                    for (size_t j = y - (std::min)(y, reach); j < (std::min)(Height, y + reach + 1); ++j)
                    {
                        const size_t end = Start[Index(right, j, k)];
                        for (size_t i = Start[Index(left, j, k)]; i < end; ++i)
                        {
                            if (!fn(Particles[i]))
                            {
                                return;
                            }
                        }
                    }
                }
            }
        };

        Bins SortParticles(Span<const LiquidVector3> positions, Span<const LiquidVector3> velocities,
                           const LiquidSurfaceFieldSettings& settings, const LiquidSurfaceField& field,
                           const LiquidVector3& first, double dx)
        {
            const size_t step = settings.SamplesPerCell;
            Bins bins{(field.CountX - 1) / step + 1, (field.CountY - 1) / step + 1,
                      (field.CountZ - 1) / step + 1, step, {}, {}};
            const auto& origin = settings.LatticeOrigin;
            const auto locate = [&](const LiquidVector3& p)
            {
                return LiquidVector3{(p.X - origin.X) / dx - first.X, (p.Y - origin.Y) / dx - first.Y,
                                     (p.Z - origin.Z) / dx - first.Z};
            };
            const auto cell = [&](const LiquidVector3& p)
            {
                return bins.Index(bins.Cell(p.X), bins.Cell(p.Y), bins.Cell(p.Z));
            };

            bins.Start.resize(bins.Width * bins.Height * bins.Depth + 1);
            for (const auto& p : positions)
            {
                ++bins.Start[cell(locate(p))];
            }
            for (size_t i = 1; i < bins.Start.size(); ++i)
            {
                bins.Start[i] += bins.Start[i - 1];
            }
            // 末尾から埋めると、累積個数の配列をそのまま先頭番号として使える。
            bins.Particles.resize(positions.size());
            for (size_t i = positions.size(); i > 0; --i)
            {
                const auto p = locate(positions[i - 1]);
                bins.Particles[--bins.Start[cell(p)]] = {p, velocities[i - 1]};
            }
            return bins;
        }

        void FindSplashes(Bins& bins, const LiquidSurfaceFieldSettings& settings)
        {
            // 立方体の中心でも頂点までの距離 √3/2 より少し大きくし、必ず負の標本を残す。
            const double radius = (std::max)(0.9, settings.ParticleRadiusCells * bins.Step);
            // ちょうど h 離れた粒が平行移動の丸めで出入りしないよう、境界に許容差を取る。
            const double threshold = bins.Step * bins.Step * (1.0 - 1.0e-12);
            ForEach(settings.Jobs, bins.Particles.size(), 128, [&](size_t i)
            {
                const auto& p = bins.Particles[i].Position;
                size_t count = 0;
                bins.Visit(bins.Cell(p.X), bins.Cell(p.X), bins.Cell(p.Y), bins.Cell(p.Z), 1, [&](const Particle& other)
                {
                    const double x = p.X - other.Position.X;
                    const double y = p.Y - other.Position.Y;
                    const double z = p.Z - other.Position.Z;
                    if (x * x + y * y + z * z < threshold)
                    {
                        ++count;
                    }
                    return count < 10;
                });
                // 自身を含む 3 粒までは半径を保ち、面を作れる 10 粒で滑らかに消す。
                const double t = (std::min)(1.0, (10.0 - count) / 7.0);
                bins.Particles[i].SplashRadius = radius * t * t * (3.0 - 2.0 * t);
            });
        }

        // 向かい合う粒の層の間では、両側の寄与が相殺されて平均位置だけが標本に近づく。
        // 各軸で標本を挟む粒の間隔を調べ、粒のない帯が広いほど外側の半径を縮める。
        struct Gap
        {
            double Lower = FloatMax;
            double Upper = FloatMax;

            void Include(double delta, double minimum)
            {
                if (delta <= 0.0)
                {
                    Lower = (std::min)(Lower, (std::max)(-delta, minimum));
                }
                if (delta >= 0.0)
                {
                    Upper = (std::min)(Upper, (std::max)(delta, minimum));
                }
            }

            double Separation(double step, double kernel) const
            {
                const double farthest = (std::max)(Lower, Upper);
                if (farthest >= kernel)
                {
                    return 0.0;
                }
                // 遠い層が集計範囲から抜けるときにも半径を連続に変える。
                const double width = std::clamp(4.0 * ((Lower + Upper) / step - 1.0), 0.0, 1.0);
                const double nearest = (std::min)(Lower, Upper);
                return width * (std::min)({1.0, 3.0 * nearest / step, 3.0 * (1.0 - farthest / kernel)});
            }
        };

        struct Sample
        {
            LiquidVector3 Offset;
            LiquidVector3 Velocity;
            double Weight = 0.0;
            double NearestSquared = FloatMax;
            double Splash = FloatMax;
            const Particle* Drop = nullptr;
            Gap X;
            Gap Y;
            Gap Z;

            void Add(const Particle& p, double x, double y, double z, double squared, double kernel)
            {
                const double kernelSquared = kernel * kernel;
                if (p.SplashRadius > 0.0 && squared < (std::max)(kernelSquared, p.SplashRadius * p.SplashRadius))
                {
                    const double distance = std::sqrt(squared) - p.SplashRadius;
                    if (distance < Splash)
                    {
                        Splash = distance;
                        Drop = &p;
                    }
                }
                if (squared >= kernelSquared)
                {
                    return;
                }
                const double a = 1.0 - squared / kernelSquared;
                // 範囲の端をかすめる粒が出入りしても、見かけのすき間が急に変わらないようにする。
                const double minimum = kernel * (1.0 - 3.0 * a);
                X.Include(x, minimum);
                Y.Include(y, minimum);
                Z.Include(z, minimum);
                const double w = a * a * a;
                NearestSquared = (std::min)(NearestSquared, squared);
                Weight += w;
                Offset.X += w * x;
                Offset.Y += w * y;
                Offset.Z += w * z;
                Velocity.X += w * p.Velocity.X;
                Velocity.Y += w * p.Velocity.Y;
                Velocity.Z += w * p.Velocity.Z;
            }

            double Distance(double radius, double step, double kernel) const
            {
                const double gap = (std::max)({X.Separation(step, kernel), Y.Separation(step, kernel),
                                               Z.Separation(step, kernel)});
                // 通常は粒間隔 0.5h の対角の半分より広くする。1.25h 離れた層の間では、
                // 標本が中央から 0.25h ずれても平滑化後に空気が残るよう 0.2h まで絞る。
                const double outer = step * (0.75 - 0.55 * gap);
                const double length = std::sqrt(Offset.X * Offset.X + Offset.Y * Offset.Y + Offset.Z * Offset.Z);
                return (std::max)(length / Weight - radius, std::sqrt(NearestSquared) - outer);
            }
        };

        void Gather(const Bins& bins, const LiquidSurfaceFieldSettings& settings, double dx,
                    LiquidSurfaceField& field, VariableArray<float>& splash)
        {
            const double kernel = settings.KernelRadiusCells * bins.Step;
            const double radius = settings.ParticleRadiusCells * bins.Step;
            const double reach = (std::max)(kernel, 0.9);
            const size_t cells = static_cast<size_t>(std::ceil(reach / bins.Step));
            constexpr size_t Band = 64;
            const size_t bands = (field.CountX - 1) / Band + 1;
            ForEach(settings.Jobs, bands * field.CountY * field.CountZ, 4, [&](size_t band)
            {
                const size_t row = band / bands;
                const size_t y = row % field.CountY;
                const size_t z = row / field.CountY;
                const size_t begin = band % bands * Band;
                const size_t end = (std::min)(begin + Band, field.CountX);
                // 各帯だけが担当する標本に書く。粒を一度読み、その粒が届く行内の全点に順に足す。
                Sample samples[Band];
                bins.Visit(begin / bins.Step, (end - 1) / bins.Step, y / bins.Step, z / bins.Step, cells,
                           [&](const Particle& p)
                {
                    const double py = p.Position.Y - y;
                    const double pz = p.Position.Z - z;
                    const double yz = py * py + pz * pz;
                    if (yz < reach * reach)
                    {
                        const double leftEdge = (std::max)(static_cast<double>(begin), p.Position.X - reach);
                        const size_t left = static_cast<size_t>(leftEdge);
                        const size_t right = (std::min)(end, static_cast<size_t>(p.Position.X + reach) + 1);
                        for (size_t x = left; x < right; ++x)
                        {
                            const double px = p.Position.X - x;
                            samples[x - begin].Add(p, px, py, pz, px * px + yz, kernel);
                        }
                    }
                    return true;
                });
                for (size_t x = begin; x < end; ++x)
                {
                    const size_t i = row * field.CountX + x;
                    const auto& s = samples[x - begin];
                    const bool bDefined = s.Weight >= (std::numeric_limits<float>::min)();
                    // 標本が粗く球だけが届くときは、その球を作った粒の速度を借りる。
                    const bool bDropOnly = !bDefined && s.Splash < 0.0;
                    const auto& v = bDropOnly ? s.Drop->Velocity : s.Velocity;
                    if (!(std::abs(v.X) <= FloatMax && std::abs(v.Y) <= FloatMax && std::abs(v.Z) <= FloatMax))
                    {
                        field.VelocityWeight[i] = -1.0f;
                        continue;
                    }
                    const double distance = bDefined ? s.Distance(radius, bins.Step, kernel) : 3.0;
                    field.Distance[i] = static_cast<float>(dx * distance);
                    // 重みの届かない外側は一定の正の値を保つ。球の内部だけは粗い格子でも残す。
                    const double drop = bDefined || bDropOnly ? (std::min)(s.Splash, reach) : 3.0;
                    splash[i] = static_cast<float>(dx * drop);
                    if (bDefined || bDropOnly)
                    {
                        field.VelocityWeight[i] = bDefined ? static_cast<float>(s.Weight) : 0.0f;
                        field.WeightedVelocity[i] = {static_cast<float>(v.X), static_cast<float>(v.Y), static_cast<float>(v.Z)};
                    }
                }
            });
        }

        void Smooth(const LiquidSurfaceFieldSettings& settings, LiquidSurfaceField& field)
        {
            const size_t row = field.CountX;
            const size_t plane = row * field.CountY;
            VariableArray<float> next(field.Distance);
            for (uint32_t pass = 0; pass < settings.SmoothingIterations; ++pass)
            {
                ForEach(settings.Jobs, field.CountY * field.CountZ, 8, [&](size_t line)
                {
                    for (size_t i = line * row; i < (line + 1) * row; ++i)
                    {
                        // 余白は常に重み 0。未定義の点は平均に含めず、境界の外も読まない。
                        if (field.VelocityWeight[i] == 0.0f)
                        {
                            continue;
                        }
                        double sum = 2.0 * field.Distance[i];
                        double weight = 2.0;
                        for (size_t j : {i - 1, i + 1, i - row, i + row, i - plane, i + plane})
                        {
                            if (field.VelocityWeight[j] > 0.0f)
                            {
                                sum += field.Distance[j];
                                weight += 1.0;
                            }
                        }
                        next[i] = static_cast<float>(sum / weight);
                    }
                });
                field.Distance.swap(next);
            }
        }
    } // namespace

    Math::IsoSurfaceGrid LiquidSurfaceField::GetGrid() const
    {
        return {Origin, CellSize, CountX, CountY, CountZ, Distance};
    }

    bool BuildLiquidSurfaceField(Span<const LiquidVector3> positions, Span<const LiquidVector3> velocities,
                                 const LiquidSurfaceFieldSettings& settings, LiquidSurfaceField& out, AnsiString& error)
    {
        error.clear();
        if (positions.size() != velocities.size())
        {
            error = "液体の粒の位置と速度の個数が一致しません。";
            return false;
        }
        if (positions.size() > VariableArray<Particle>{}.max_size())
        {
            error = "液面に使う粒の個数が配列の上限を超えています。";
            return false;
        }
        const auto& origin = settings.LatticeOrigin;
        if (!IsFinite(origin) || settings.SamplesPerCell < 1 || settings.SamplesPerCell > 4
            || !(settings.KernelRadiusCells > 0.5 && settings.KernelRadiusCells <= 4.0)
            || !(settings.ParticleRadiusCells > 0.0 && settings.ParticleRadiusCells <= 2.0
                 && settings.ParticleRadiusCells < settings.KernelRadiusCells)
            || settings.SmoothingIterations > 32 || settings.MaxSampleCount == 0)
        {
            error = "液面の格子の起点、標本数、半径または平滑化の回数が不正です。";
            return false;
        }
        const double dx = settings.SolverCellSize / settings.SamplesPerCell;
        if (!(dx >= (std::numeric_limits<float>::min)() && dx <= FloatMax / 32.0))
        {
            error = "液面の標本の間隔が表せる範囲を外れています。";
            return false;
        }
        LiquidSurfaceField field;
        if (positions.empty())
        {
            out = std::move(field);
            return true;
        }
        LiquidVector3 low = positions[0];
        LiquidVector3 high = low;
        for (size_t i = 0; i < positions.size(); ++i)
        {
            const auto& p = positions[i];
            if (!IsFinite(p) || !IsFinite(velocities[i]))
            {
                error = "液体の粒の位置または速度に有限でない値があります。";
                return false;
            }
            low = {(std::min)(low.X, p.X), (std::min)(low.Y, p.Y), (std::min)(low.Z, p.Z)};
            high = {(std::max)(high.X, p.X), (std::max)(high.Y, p.Y), (std::max)(high.Z, p.Z)};
        }

        const double margin = std::ceil(settings.KernelRadiusCells * settings.SamplesPerCell) + 1;
        LiquidVector3 first;
        field.CellSize = static_cast<float>(dx);
        if (!FitAxis(low.X, high.X, origin.X, dx, margin, first.X, field.CountX, field.Origin.x, error)
            || !FitAxis(low.Y, high.Y, origin.Y, dx, margin, first.Y, field.CountY, field.Origin.y, error)
            || !FitAxis(low.Z, high.Z, origin.Z, dx, margin, first.Z, field.CountZ, field.Origin.z, error))
        {
            return false;
        }
        const size_t limit = (std::min)(settings.MaxSampleCount, field.WeightedVelocity.max_size());
        if (limit / field.CountX / field.CountY < field.CountZ)
        {
            error = "余白を含む液面の標本数が上限を超えています。";
            return false;
        }
        try
        {
            const size_t count = field.CountX * field.CountY * field.CountZ;
            field.Distance.resize(count);
            field.WeightedVelocity.resize(count);
            field.VelocityWeight.resize(count);
            VariableArray<float> splash(count);
            {
                auto bins = SortParticles(positions, velocities, settings, field, first, dx);
                FindSplashes(bins, settings);
                Gather(bins, settings, dx, field, splash);
            }
            if (std::find(field.VelocityWeight.begin(), field.VelocityWeight.end(), -1.0f) != field.VelocityWeight.end())
            {
                error = "液面の重み付き速度が格子に保存できる範囲を超えています。";
                return false;
            }
            if (settings.SmoothingIterations > 0)
            {
                Smooth(settings, field);
            }
            for (size_t i = 0; i < count; ++i)
            {
                field.Distance[i] = (std::min)(field.Distance[i], splash[i]);
                // 球だけが届いた点は、平滑化の平均に入れず、ここで 1 粒分の重みを与える。
                if (splash[i] < 0.0f && field.VelocityWeight[i] == 0.0f)
                {
                    field.VelocityWeight[i] = 1.0f;
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            error = "液面の格子を作るメモリを確保できません。";
            return false;
        }
        out = std::move(field);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

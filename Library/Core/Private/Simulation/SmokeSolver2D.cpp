/**
 * @file SmokeSolver2D.cpp
 * @brief 中点法で流れをさかのぼり、単調な 3 次補間で移流した後、外力と圧力で面速度を更新する。
 */

#include "Simulation/SmokeSolver2D.h"
#include "Container/FixedArray.h"
#include "Random/RandomHash.h"
#include "Thread/JobSystem.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <numbers>
#include <utility>

namespace NorvesLib::Core::Simulation
{
    namespace
    {
        constexpr auto Wall = SmokeBoundaryType::Wall;

        bool Nonnegative(double value) noexcept
        {
            return std::isfinite(value) && value >= 0.0;
        }

        bool Positive(double value) noexcept
        {
            return std::isfinite(value) && value > 0.0;
        }

        // 補間では切り下げた番号の次の点まで読む。
        bool ValidScale(double scale, double strength, double extent) noexcept
        {
            return std::isfinite(scale) && (strength == 0.0 || (scale > 0.0 && extent / scale < INT32_MAX));
        }

        bool ValidConfig(const SmokeConfig2D& c, double extent) noexcept
        {
            const auto& b = c.Boundaries;
            return Positive(c.CellSize) && std::isfinite(extent) &&
                   std::isfinite(c.BuoyancyPerTemperature) && std::isfinite(c.WeightPerDensity) &&
                   Nonnegative(c.VorticityConfinement) && Nonnegative(c.TurbulenceStrength) &&
                   ValidScale(c.TurbulenceScale, c.TurbulenceStrength, extent) && Nonnegative(c.TurbulenceRate) &&
                   Nonnegative(c.DensityDissipation) && Nonnegative(c.TemperatureDissipation) &&
                   Nonnegative(c.VelocityDissipation) && b.Left <= Wall && b.Right <= Wall && b.Bottom <= Wall &&
                   b.Top <= Wall && Positive(c.CflNumber) && Positive(c.MaxTimeStep) &&
                   Positive(c.PressureTolerance) && c.MaxPressureIterations > 0 && c.RowsPerBand > 0;
        }

        bool ValidSource(const SmokeSource2D& s, double extent) noexcept
        {
            return std::isfinite(s.CenterX) && std::isfinite(s.CenterY) && Positive(s.Radius) &&
                   s.EdgeSoftness >= 0.0 && s.EdgeSoftness <= 1.0 && Nonnegative(s.DensityRate) &&
                   Nonnegative(s.TemperatureRate) && std::isfinite(s.VelocityX) && std::isfinite(s.VelocityY) &&
                   Nonnegative(s.VelocityRate) && s.NoiseAmount >= 0.0 && s.NoiseAmount <= 1.0 &&
                   ValidScale(s.NoiseScale, s.NoiseAmount, extent) && Nonnegative(s.NoiseRate) &&
                   Nonnegative(s.StartTime) && s.EndTime >= s.StartTime &&
                   (s.NoiseAmount == 0.0 || (s.StartTime * s.NoiseRate < INT32_MAX &&
                    (std::isinf(s.EndTime) || s.EndTime * s.NoiseRate < INT32_MAX)));
        }

        double Mean(double a, double b) noexcept
        {
            return 0.5 * a + 0.5 * b;
        }

        // 流線をたどるときの速度は、面の値を双線形補間して求める。
        double ReadBilinear(const double* field, size_t width, size_t height, double x, double y) noexcept
        {
            x = std::clamp(x, 0.0, static_cast<double>(width - 1));
            y = std::clamp(y, 0.0, static_cast<double>(height - 1));
            const size_t left = static_cast<size_t>(x);
            const size_t bottom = static_cast<size_t>(y);
            const size_t right = std::min(left + 1, width - 1);
            const size_t top = std::min(bottom + 1, height - 1);
            const double low = std::lerp(field[bottom * width + left], field[bottom * width + right], x - left);
            const double high = std::lerp(field[top * width + left], field[top * width + right], x - left);
            return std::lerp(low, high, y - bottom);
        }

        // 補正を足す方法は急な境目で 1 升ごとの揺れを作るため、傾きを制限した 3 次エルミート補間を使う。
        double MonotoneCubic(double before, double left, double right, double after, double t) noexcept
        {
            if (left == right || t == 0.0)
            {
                return left;
            }
            const double delta = right - left;
            // 両端の中央差分を、区間の差と同じ符号で絶対値が 3 倍以内の範囲に収める。
            const double low = std::min(0.0, 3.0 * delta);
            const double high = std::max(0.0, 3.0 * delta);
            const double start = std::clamp(0.5 * (right - before), low, high);
            const double end = std::clamp(0.5 * (after - left), low, high);
            const double quadratic = 3.0 * delta - 2.0 * start - end;
            const double cubic = start + end - 2.0 * delta;
            const double value = left + t * (start + t * (quadratic + t * cubic));
            if (!std::isfinite(value))
            {
                return value;
            }
            return std::clamp(value, std::min(left, right), std::max(left, right));
        }

        double ReadCubic(const double* field, ptrdiff_t width, ptrdiff_t height, double x, double y,
                         const SmokeBoundaries2D* scalarEdges) noexcept
        {
            // 1 標本以上外では値が一定になる。遠くへ出た座標も整数への変換前に切り詰める。
            x = std::clamp(x, -1.0, static_cast<double>(width));
            y = std::clamp(y, -1.0, static_cast<double>(height));
            const ptrdiff_t left = static_cast<ptrdiff_t>(std::floor(x));
            const ptrdiff_t bottom = static_cast<ptrdiff_t>(std::floor(y));
            Container::FixedArray<double, 4> rows;
            for (ptrdiff_t k = 0; k < 4; ++k)
            {
                const ptrdiff_t j = bottom + k - 1;
                if (scalarEdges && ((j < 0 && scalarEdges->Bottom != Wall) || (j >= height && scalarEdges->Top != Wall)))
                {
                    rows[k] = 0.0;
                    continue;
                }
                const double* row = field + std::clamp<ptrdiff_t>(j, 0, height - 1) * width;
                const auto sample = [&](ptrdiff_t i)
                {
                    if (scalarEdges && ((i < 0 && scalarEdges->Left != Wall) || (i >= width && scalarEdges->Right != Wall)))
                    {
                        return 0.0;
                    }
                    return row[std::clamp<ptrdiff_t>(i, 0, width - 1)];
                };
                rows[k] = MonotoneCubic(sample(left - 1), sample(left), sample(left + 1), sample(left + 2), x - left);
                if (!std::isfinite(rows[k]))
                {
                    return rows[k];
                }
            }
            return MonotoneCubic(rows[0], rows[1], rows[2], rows[3], y - bottom);
        }

        bool Finite(SmokePoint2D p) noexcept
        {
            return std::isfinite(p.X) && std::isfinite(p.Y);
        }

        struct Flow
        {
            const double* U;
            const double* V;
            size_t Width;
            size_t Height;

            SmokePoint2D Velocity(SmokePoint2D p) const noexcept
            {
                return {ReadBilinear(U, Width + 1, Height, p.X, p.Y - 0.5),
                        ReadBilinear(V, Width, Height + 1, p.X - 0.5, p.Y)};
            }

            bool Trace(SmokePoint2D p, double ratio, SmokePoint2D& end) const noexcept
            {
                const auto v = Velocity(p);
                const SmokePoint2D mid{p.X + 0.5 * ratio * v.X, p.Y + 0.5 * ratio * v.Y};
                if (!Finite(mid))
                {
                    return false;
                }
                const auto vm = Velocity(mid);
                end = {p.X + ratio * vm.X, p.Y + ratio * vm.Y};
                return Finite(end);
            }
        };

        double Smooth(double t) noexcept
        {
            return t * t * (3.0 - 2.0 * t);
        }

        double Shape(const SmokeSource2D& s, double x, double y) noexcept
        {
            const double distance = std::hypot(x - s.CenterX, y - s.CenterY);
            if (distance > s.Radius)
            {
                return 0.0;
            }
            if (s.EdgeSoftness == 0.0)
            {
                return 1.0;
            }
            return Smooth(std::min(1.0, (1.0 - distance / s.Radius) / s.EdgeSoftness));
        }

        // 時間方向も同じ格子雑音を用いる。源は区間平均、乱れは一時点の値を読む。
        double Noise(double x, double y, double begin, double end, uint32_t seed) noexcept
        {
            const int32_t ix = static_cast<int32_t>(x);
            const int32_t iy = static_cast<int32_t>(y);
            const double sx = Smooth(x - ix);
            const double sy = Smooth(y - iy);
            const auto plane = [&](int32_t z)
            {
                const auto value = [&](int32_t i, int32_t j)
                {
                    return static_cast<double>(Random::NvHashToUnit(Random::NvHashCell({i, j, z}, seed)));
                };
                return std::lerp(std::lerp(value(ix, iy), value(ix + 1, iy), sx),
                                 std::lerp(value(ix, iy + 1), value(ix + 1, iy + 1), sx), sy);
            };

            int32_t z = static_cast<int32_t>(begin);
            double lower = plane(z);
            double sum = 0.0;
            double t = begin;
            do
            {
                const double upper = plane(z + 1);
                const double next = std::min(end, static_cast<double>(z + 1));
                // 3 次の補間の区間平均は両端と中点から厳密に求まる。
                const double a = t - z;
                const double b = next - z;
                const double weight = (Smooth(a) + 4.0 * Smooth(Mean(a, b)) + Smooth(b)) / 6.0;
                const double n = std::lerp(lower, upper, weight);
                if (t == begin && next == end)
                {
                    return n;
                }
                sum += n * (next - t);
                lower = upper;
                t = next;
                ++z;
            } while (t < end);
            return std::clamp(sum / (end - begin), 0.0, 1.0);
        }

        double Relaxation(size_t width, size_t height, const SmokeBoundaries2D& b) noexcept
        {
            const auto cosine = [](double n, SmokeBoundaryType low, SmokeBoundaryType high)
            {
                if (low == Wall && high == Wall)
                {
                    return 1.0;
                }
                return std::cos(std::numbers::pi / ((low == high ? n : 2.0 * n) + 1.0));
            };
            double rho = Mean(cosine(width, b.Left, b.Right), cosine(height, b.Bottom, b.Top));
            if (b.Left == Wall && b.Right == Wall && b.Bottom == Wall && b.Top == Wall)
            {
                rho = Mean(1.0, std::cos(std::numbers::pi / std::max(width, height)));
            }
            return 2.0 / (1.0 + std::sqrt(1.0 - rho * rho));
        }
    }

    SmokeResult2D SmokeSolver2D::Initialize(size_t width, size_t height, const SmokeConfig2D& config) noexcept
    {
        if (width == 0 || height == 0)
        {
            return SmokeResult2D::InvalidDimensions;
        }
        // 圧力の外周 1 層を含む最大の配列を基準に、全配列のバイト数が収まるか調べる。
        constexpr size_t MaxCount = SIZE_MAX / (17 * sizeof(double) + sizeof(uint8_t));
        if (width > MaxCount - 2 || height > MaxCount - 2 || height + 2 > MaxCount / (width + 2))
        {
            return SmokeResult2D::CellCountOverflow;
        }
        if (!ValidConfig(config, std::max(width, height) * config.CellSize))
        {
            return SmokeResult2D::InvalidConfig;
        }

        try
        {
            const size_t count = width * height;
            State current;
            current.Density.resize(count);
            current.Temperature.resize(count);
            current.U.resize(count + height);
            current.V.resize(count + width);
            current.Pressure.resize((width + 2) * (height + 2));
            State next = current;
            Workspace work;
            work.Curl.resize(count);
            work.Potential.resize((width + 1) * (height + 1));
            work.ForceX.resize(count);
            work.ForceY.resize(count);
            work.Divergence.resize(count);
            work.InverseDegree.resize(count);
            work.RowMax.resize(height + 1);
            work.BandSucceeded.resize(1 + height / static_cast<size_t>(config.RowsPerBand));

            const auto& b = config.Boundaries;
            for (size_t y = 0; y < height; ++y)
            {
                for (size_t x = 0; x < width; ++x)
                {
                    const int degree = 4 - (x == 0 && b.Left == Wall) - (x + 1 == width && b.Right == Wall)
                                         - (y == 0 && b.Bottom == Wall) - (y + 1 == height && b.Top == Wall);
                    // 全面が壁の 1 升では速度も発散も常に 0 になる。
                    work.InverseDegree[y * width + x] = degree ? 1.0 / degree : 0.0;
                }
            }
            m_Current = std::move(current);
            m_Next = std::move(next);
            m_Work = std::move(work);
        }
        catch (const std::bad_alloc&)
        {
            return SmokeResult2D::AllocationFailed;
        }
        m_Width = width;
        m_Height = height;
        m_Config = config;
        m_Sources.clear();
        m_ElapsedTime = 0.0;
        return SmokeResult2D::Success;
    }

    SmokeResult2D SmokeSolver2D::SetSources(Container::Span<const SmokeSource2D> sources) noexcept
    {
        if (!m_Width)
        {
            return SmokeResult2D::NotInitialized;
        }
        if (sources.empty())
        {
            m_Sources.clear();
            return SmokeResult2D::Success;
        }
        if (!sources.data() || sources.size() > m_Sources.max_size())
        {
            return SmokeResult2D::InvalidSource;
        }
        for (const auto& source : sources)
        {
            if (!ValidSource(source, std::max(m_Width, m_Height) * m_Config.CellSize))
            {
                return SmokeResult2D::InvalidSource;
            }
        }
        try
        {
            Container::VariableArray<SmokeSource2D> copy(sources.begin(), sources.end());
            m_Sources.swap(copy);
        }
        catch (const std::bad_alloc&)
        {
            return SmokeResult2D::AllocationFailed;
        }
        return SmokeResult2D::Success;
    }

    SmokeResult2D SmokeSolver2D::SetTracers(Container::Span<const SmokePoint2D> tracers) noexcept
    {
        if (!m_Width)
        {
            return SmokeResult2D::NotInitialized;
        }
        if (tracers.empty())
        {
            m_Current.Tracers.clear();
            m_Next.Tracers.clear();
            return SmokeResult2D::Success;
        }
        if (!tracers.data() || tracers.size() > m_Current.Tracers.max_size() ||
            !std::all_of(tracers.begin(), tracers.end(), Finite))
        {
            return SmokeResult2D::InvalidTracer;
        }
        try
        {
            Container::VariableArray<SmokePoint2D> copy(tracers.begin(), tracers.end());
            m_Next.Tracers.resize(copy.size());
            m_Current.Tracers.swap(copy);
        }
        catch (const std::bad_alloc&)
        {
            return SmokeResult2D::AllocationFailed;
        }
        return SmokeResult2D::Success;
    }

    SmokePoint2D SmokeSolver2D::GetVelocity(size_t x, size_t y) const noexcept
    {
        if (x >= m_Width || y >= m_Height)
        {
            return {};
        }
        const size_t u = y * (m_Width + 1) + x;
        const size_t v = y * m_Width + x;
        return {Mean(m_Current.U[u], m_Current.U[u + 1]), Mean(m_Current.V[v], m_Current.V[v + m_Width])};
    }

    template<typename Process>
    bool SmokeSolver2D::ForRows(size_t height, const Process& process)
    {
        const size_t rows = static_cast<size_t>(m_Config.RowsPerBand);
        const size_t count = 1 + (height - 1) / rows;
        const auto run = [&](size_t band) noexcept
        {
            const size_t begin = band * rows;
            m_Work.BandSucceeded[band] = process(begin, std::min(begin + rows, height));
        };
        if (m_Config.Jobs)
        {
            m_Config.Jobs->ParallelFor(count, 1, run);
        }
        else
        {
            for (size_t band = 0; band < count; ++band)
            {
                run(band);
            }
        }
        for (size_t band = 0; band < count; ++band)
        {
            if (!m_Work.BandSucceeded[band])
            {
                return false;
            }
        }
        return true;
    }

    bool SmokeSolver2D::MeasureSpeed(double& speed)
    {
        const Flow flow{m_Current.U.data(), m_Current.V.data(), m_Width, m_Height};
        // 半升ごとの矩形内では速度は双線形なので、速さの最大値はその頂点のどれかにある。
        const bool bOk = ForRows(m_Height + 1, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                double row = 0.0;
                const size_t last = y == m_Height ? 2 * y : 2 * y + 1;
                for (size_t j = 2 * y; j <= last; ++j)
                {
                    for (size_t i = 0; i <= 2 * m_Width; ++i)
                    {
                        const auto v = flow.Velocity({0.5 * i, 0.5 * j});
                        const double magnitude = std::hypot(v.X, v.Y);
                        if (!std::isfinite(magnitude))
                        {
                            return false;
                        }
                        row = std::max(row, magnitude);
                    }
                }
                m_Work.RowMax[y] = row;
            }
            return true;
        });
        if (bOk)
        {
            speed = *std::max_element(m_Work.RowMax.begin(), m_Work.RowMax.end());
        }
        return bOk;
    }

    bool SmokeSolver2D::MoveTracers(double dt) noexcept
    {
        const Flow flow{m_Current.U.data(), m_Current.V.data(), m_Width, m_Height};
        const double h = m_Config.CellSize;
        const auto velocity = [&](SmokePoint2D p)
        {
            return flow.Velocity({std::clamp(p.X, 0.0, m_Width * h) / h,
                                  std::clamp(p.Y, 0.0, m_Height * h) / h});
        };
        // 領域の外に出た点の座標は切り詰めず、速度を読む位置だけを縁に戻す。
        for (size_t i = 0; i < m_Current.Tracers.size(); ++i)
        {
            const auto p = m_Current.Tracers[i];
            const auto v = velocity(p);
            const SmokePoint2D mid{p.X + 0.5 * dt * v.X, p.Y + 0.5 * dt * v.Y};
            if (!Finite(mid))
            {
                return false;
            }
            const auto vm = velocity(mid);
            m_Next.Tracers[i] = {p.X + dt * vm.X, p.Y + dt * vm.Y};
            if (!Finite(m_Next.Tracers[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool SmokeSolver2D::Advect(const Field& input, Field& output, size_t width, size_t height, double dt, double decay)
    {
        const Flow flow{m_Current.U.data(), m_Current.V.data(), m_Width, m_Height};
        const double ratio = dt / m_Config.CellSize;
        const double offsetX = width == m_Width ? 0.5 : 0.0;
        const double offsetY = height == m_Height ? 0.5 : 0.0;
        // 開いた辺から入る空気の密度と温度差は 0。速度はどの辺でも縁の値を延長する。
        const auto* scalarEdges = width == m_Width && height == m_Height ? &m_Config.Boundaries : nullptr;
        return ForRows(height, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                for (size_t x = 0; x < width; ++x)
                {
                    SmokePoint2D p;
                    if (!flow.Trace({x + offsetX, y + offsetY}, -ratio, p))
                    {
                        return false;
                    }
                    const double value = ReadCubic(input.data(), width, height, p.X - offsetX, p.Y - offsetY, scalarEdges);
                    const size_t i = y * width + x;
                    output[i] = value * decay;
                    if (!std::isfinite(output[i]))
                    {
                        return false;
                    }
                }
            }
            return true;
        });
    }

    bool SmokeSolver2D::ApplySources(double endTime)
    {
        const double h = m_Config.CellSize;
        const auto& b = m_Config.Boundaries;
        for (const auto& s : m_Sources)
        {
            const double start = std::max(m_ElapsedTime, s.StartTime);
            const double stop = std::min(endTime, s.EndTime);
            if (stop <= start)
            {
                continue;
            }
            const double tau = stop - start;
            if (!std::isfinite(s.VelocityRate * tau) ||
                (s.NoiseAmount > 0.0 && !(stop * s.NoiseRate < INT32_MAX)))
            {
                return false;
            }
            const double blend = -std::expm1(-s.VelocityRate * tau);
            if (!ForRows(m_Height + 1, [&](size_t begin, size_t end)
            {
                for (size_t y = begin; y < end; ++y)
                {
                    for (size_t x = 0; x <= m_Width; ++x)
                    {
                        const double cx = x < m_Width ? (x + 0.5) * h : 0.0;
                        const double cy = y < m_Height ? (y + 0.5) * h : 0.0;
                        if (x < m_Width && y < m_Height)
                        {
                            const double shape = Shape(s, cx, cy);
                            if (shape > 0.0)
                            {
                                double amount = tau * shape;
                                if (s.NoiseAmount > 0.0)
                                {
                                    const double n = Noise(cx / s.NoiseScale, cy / s.NoiseScale,
                                                           start * s.NoiseRate, stop * s.NoiseRate, s.NoiseSeed);
                                    amount *= 1.0 + s.NoiseAmount * (2.0 * n - 1.0);
                                }
                                const size_t i = y * m_Width + x;
                                m_Next.Density[i] += s.DensityRate * amount;
                                m_Next.Temperature[i] += s.TemperatureRate * amount;
                                if (!std::isfinite(m_Next.Density[i]) || !std::isfinite(m_Next.Temperature[i]))
                                {
                                    return false;
                                }
                            }
                        }
                        if (blend > 0.0 && y < m_Height && !(x == 0 && b.Left == Wall) &&
                            !(x == m_Width && b.Right == Wall))
                        {
                            double& u = m_Next.U[y * (m_Width + 1) + x];
                            u = std::lerp(u, s.VelocityX, blend * Shape(s, x * h, cy));
                        }
                        if (blend > 0.0 && x < m_Width && !(y == 0 && b.Bottom == Wall) &&
                            !(y == m_Height && b.Top == Wall))
                        {
                            double& v = m_Next.V[y * m_Width + x];
                            v = std::lerp(v, s.VelocityY, blend * Shape(s, cx, y * h));
                        }
                    }
                }
                return true;
            }))
            {
                return false;
            }
        }
        return true;
    }

    bool SmokeSolver2D::ApplyForces(double dt)
    {
        const size_t w = m_Width;
        const size_t h = m_Height;
        const auto& c = m_Config;
        const auto& b = c.Boundaries;
        const bool bCurl = c.VorticityConfinement > 0.0;
        const bool bNoise = c.TurbulenceStrength > 0.0;
        const double time = bNoise ? (m_ElapsedTime + 0.5 * dt) * c.TurbulenceRate : 0.0;
        if (!(time < INT32_MAX))
        {
            return false;
        }

        // 先に全域の渦度を固定し、隣の面を更新する順番が力に影響しないようにする。
        if (bCurl && !ForRows(h, [&](size_t begin, size_t end)
        {
            const auto u = [&](size_t x, size_t y)
            {
                const size_t i = y * (w + 1) + x;
                return Mean(m_Next.U[i], m_Next.U[i + 1]);
            };
            const auto v = [&](size_t x, size_t y)
            {
                const size_t i = y * w + x;
                return Mean(m_Next.V[i], m_Next.V[i + w]);
            };
            for (size_t y = begin; y < end; ++y)
            {
                for (size_t x = 0; x < w; ++x)
                {
                    const double dv = v(std::min(x + 1, w - 1), y) - v(x ? x - 1 : x, y);
                    const double du = u(x, std::min(y + 1, h - 1)) - u(x, y ? y - 1 : y);
                    const double curl = 0.5 * (dv - du) / c.CellSize;
                    if (!std::isfinite(curl))
                    {
                        return false;
                    }
                    m_Work.Curl[y * w + x] = curl;
                }
            }
            return true;
        }))
        {
            return false;
        }

        if (!ForRows(h + 1, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                for (size_t x = 0; x <= w; ++x)
                {
                    if (bNoise)
                    {
                        m_Work.Potential[y * (w + 1) + x] = Noise(x * c.CellSize / c.TurbulenceScale,
                            y * c.CellSize / c.TurbulenceScale, time, time, c.TurbulenceSeed);
                    }
                    if (x == w || y == h)
                    {
                        continue;
                    }
                    const size_t i = y * w + x;
                    double fx = 0.0;
                    double fy = c.BuoyancyPerTemperature * m_Next.Temperature[i] - c.WeightPerDensity * m_Next.Density[i];
                    if (bCurl)
                    {
                        const auto magnitude = [&](size_t j)
                        {
                            return std::abs(m_Work.Curl[j]);
                        };
                        const double dx = magnitude(x + 1 < w ? i + 1 : i) - magnitude(x ? i - 1 : i);
                        const double dy = magnitude(y + 1 < h ? i + w : i) - magnitude(y ? i - w : i);
                        const double norm = std::hypot(dx, dy) + 2.0 * c.CellSize * 1.0e-12;
                        if (!Positive(norm))
                        {
                            return false;
                        }
                        // 外積 N × (0, 0, ω) の成分は (Ny ω, -Nx ω)。
                        const double strength = c.VorticityConfinement * c.CellSize * m_Work.Curl[i];
                        fx = strength * (dy / norm);
                        fy -= strength * (dx / norm);
                    }
                    if (!std::isfinite(fx) || !std::isfinite(fy))
                    {
                        return false;
                    }
                    m_Work.ForceX[i] = fx;
                    m_Work.ForceY[i] = fy;
                }
            }
            return true;
        }))
        {
            return false;
        }

        return ForRows(h + 1, [&](size_t begin, size_t end)
        {
            const auto turbulence = [&](size_t a, size_t d, double difference)
            {
                const double density = Mean(m_Next.Density[a], m_Next.Density[d]);
                return std::min(1.0, density) * c.TurbulenceStrength * (difference * c.TurbulenceScale / c.CellSize);
            };
            for (size_t y = begin; y < end; ++y)
            {
                for (size_t x = 0; x <= w; ++x)
                {
                    const size_t i = y * w + x;
                    const size_t j = y * (w + 1) + x;
                    if (y < h)
                    {
                        if ((x == 0 && b.Left == Wall) || (x == w && b.Right == Wall))
                        {
                            m_Next.U[j] = 0.0;
                        }
                        else
                        {
                            const size_t left = x ? i - 1 : i;
                            const size_t right = x < w ? i : i - 1;
                            double force = Mean(m_Work.ForceX[left], m_Work.ForceX[right]);
                            if (bNoise)
                            {
                                force += turbulence(left, right, m_Work.Potential[j + w + 1] - m_Work.Potential[j]);
                            }
                            m_Next.U[j] += dt * force;
                            if (!std::isfinite(m_Next.U[j]))
                            {
                                return false;
                            }
                        }
                    }
                    if (x < w)
                    {
                        if ((y == 0 && b.Bottom == Wall) || (y == h && b.Top == Wall))
                        {
                            m_Next.V[i] = 0.0;
                        }
                        else
                        {
                            const size_t below = y ? i - w : i;
                            const size_t above = y < h ? i : i - w;
                            double force = Mean(m_Work.ForceY[below], m_Work.ForceY[above]);
                            if (bNoise)
                            {
                                force += turbulence(below, above, m_Work.Potential[j] - m_Work.Potential[j + 1]);
                            }
                            m_Next.V[i] += dt * force;
                            if (!std::isfinite(m_Next.V[i]))
                            {
                                return false;
                            }
                        }
                    }
                }
            }
            return true;
        });
    }

    SmokeResult2D SmokeSolver2D::Project(SmokeStepResult2D& step)
    {
        const size_t w = m_Width;
        const size_t h = m_Height;
        const size_t stride = w + 2;
        const auto& b = m_Config.Boundaries;
        const double omega = Relaxation(w, h, b);
        const double ratio = step.TimeStep / m_Config.CellSize;
        const auto& u = m_Next.U;
        const auto& v = m_Next.V;
        // 外周の q は常に 0。壁では対応する対角項も除いてある。
        auto& q = m_Next.Pressure;
        std::copy(m_Current.Pressure.begin(), m_Current.Pressure.end(), q.begin());
        if (!ForRows(h, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                for (size_t x = 0; x < w; ++x)
                {
                    const size_t i = y * w + x;
                    const size_t j = i + y;
                    const double flux = (u[j + 1] - u[j]) + (v[i + w] - v[i]);
                    if (!std::isfinite(flux))
                    {
                        return false;
                    }
                    m_Work.Divergence[i] = flux;
                }
            }
            return true;
        }))
        {
            return SmokeResult2D::NumericalFailure;
        }

        const auto correctedU = [&](size_t x, size_t y)
        {
            if ((x == 0 && b.Left == Wall) || (x == w && b.Right == Wall))
            {
                return 0.0;
            }
            const size_t k = (y + 1) * stride + x;
            return u[y * (w + 1) + x] - (q[k + 1] - q[k]);
        };
        const auto correctedV = [&](size_t x, size_t y)
        {
            if ((y == 0 && b.Bottom == Wall) || (y == h && b.Top == Wall))
            {
                return 0.0;
            }
            const size_t k = y * stride + x + 1;
            return v[y * w + x] - (q[k + stride] - q[k]);
        };
        const auto residual = [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                double row = 0.0;
                double left = correctedU(0, y);
                for (size_t x = 0; x < w; ++x)
                {
                    const double right = correctedU(x + 1, y);
                    const double flux = (right - left) + (correctedV(x, y + 1) - correctedV(x, y));
                    if (!std::isfinite(flux))
                    {
                        return false;
                    }
                    row = std::max(row, std::abs(flux));
                    left = right;
                }
                m_Work.RowMax[y] = row;
            }
            return true;
        };

        for (;;)
        {
            // 実際に書き戻す速度から測ると、圧力差を引いた際の丸めも停止判定に含まれる。
            if (!ForRows(h, residual))
            {
                return SmokeResult2D::NumericalFailure;
            }
            step.MaxDivergence = *std::max_element(m_Work.RowMax.begin(), m_Work.RowMax.begin() + h) * ratio;
            if (!std::isfinite(step.MaxDivergence))
            {
                return SmokeResult2D::NumericalFailure;
            }
            if (step.MaxDivergence <= m_Config.PressureTolerance)
            {
                break;
            }
            if (step.PressureIterations == m_Config.MaxPressureIterations)
            {
                return SmokeResult2D::PressureNotConverged;
            }

            const uint32_t count = std::min(8u, m_Config.MaxPressureIterations - step.PressureIterations);
            for (uint32_t sweep = 0; sweep < count; ++sweep)
            {
                // 同色同士は面を共有しない。色が変わるたびに全帯の終了を待つ。
                for (size_t color = 0; color < 2; ++color)
                {
                    if (!ForRows(h, [&](size_t begin, size_t end)
                    {
                        for (size_t y = begin; y < end; ++y)
                        {
                            for (size_t x = (y + color) % 2; x < w; x += 2)
                            {
                                const size_t i = y * w + x;
                                const size_t k = (y + 1) * stride + x + 1;
                                const double sum = (q[k - 1] + q[k + 1]) + (q[k - stride] + q[k + stride]);
                                const double target = (sum - m_Work.Divergence[i]) * m_Work.InverseDegree[i];
                                q[k] += omega * (target - q[k]);
                            }
                        }
                        return true;
                    }))
                    {
                        return SmokeResult2D::NumericalFailure;
                    }
                }
            }
            step.PressureIterations += count;
        }

        const bool bOk = ForRows(h + 1, [&](size_t begin, size_t end)
        {
            for (size_t y = begin; y < end; ++y)
            {
                if (y < h)
                {
                    for (size_t x = 0; x <= w; ++x)
                    {
                        m_Next.U[y * (w + 1) + x] = correctedU(x, y);
                    }
                }
                for (size_t x = 0; x < w; ++x)
                {
                    m_Next.V[y * w + x] = correctedV(x, y);
                }
            }
            return true;
        });
        return bOk ? SmokeResult2D::Success : SmokeResult2D::NumericalFailure;
    }

    SmokeStepResult2D SmokeSolver2D::Step(double maxTimeStep) noexcept
    {
        if (!m_Width)
        {
            return {SmokeResult2D::NotInitialized};
        }
        if (!Positive(maxTimeStep))
        {
            return {SmokeResult2D::InvalidTimeStep};
        }
        try
        {
            SmokeStepResult2D step;
            if (!MeasureSpeed(step.MaxSpeed))
            {
                return {SmokeResult2D::NumericalFailure};
            }
            const auto& c = m_Config;
            double dt = std::min(c.MaxTimeStep, maxTimeStep);
            if (step.MaxSpeed > 0.0)
            {
                const double limit = c.CflNumber * c.CellSize / step.MaxSpeed;
                if (!Positive(limit))
                {
                    return {SmokeResult2D::NumericalFailure};
                }
                dt = std::min(dt, limit);
            }
            const double end = m_ElapsedTime + dt;
            if (!std::isfinite(end) || end <= m_ElapsedTime || !Positive(dt / c.CellSize) ||
                !std::isfinite(dt * std::max({c.DensityDissipation, c.TemperatureDissipation, c.VelocityDissipation})))
            {
                return {SmokeResult2D::NumericalFailure};
            }
            step.TimeStep = dt;
            const double densityDecay = std::exp(-c.DensityDissipation * dt);
            const double temperatureDecay = std::exp(-c.TemperatureDissipation * dt);
            const double decay = std::exp(-c.VelocityDissipation * dt);
            if (!MoveTracers(dt) ||
                !Advect(m_Current.Density, m_Next.Density, m_Width, m_Height, dt, densityDecay) ||
                !Advect(m_Current.Temperature, m_Next.Temperature, m_Width, m_Height, dt, temperatureDecay) ||
                !Advect(m_Current.U, m_Next.U, m_Width + 1, m_Height, dt, decay) ||
                !Advect(m_Current.V, m_Next.V, m_Width, m_Height + 1, dt, decay) ||
                !ApplySources(end) || !ApplyForces(dt))
            {
                return {SmokeResult2D::NumericalFailure};
            }
            step.Result = Project(step);
            if (step.Result != SmokeResult2D::Success)
            {
                return step;
            }
            // 圧力の初期値と運ぶ点も、全ての計算が成功してからまとめて更新する。
            std::swap(m_Current, m_Next);
            m_ElapsedTime = end;
            return step;
        }
        catch (const std::bad_alloc&)
        {
            return {SmokeResult2D::AllocationFailed};
        }
        catch (...)
        {
            return {SmokeResult2D::NumericalFailure};
        }
    }
}

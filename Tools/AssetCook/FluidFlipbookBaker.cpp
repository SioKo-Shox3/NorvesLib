// 煙の格子を画素にまとめ、次のコマまでの移動量を再生側の座標で記録する。
#include "FluidFlipbookBaker.h"

#include "Random/RandomHash.h"
#include "Simulation/SmokeSolver2D.h"

#include <algorithm>
#include <charconv>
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
        using Core::Simulation::SmokeBoundaryType;
        using Core::Simulation::SmokeConfig2D;
        using Core::Simulation::SmokePoint2D;
        using Core::Simulation::SmokeResult2D;
        using Core::Simulation::SmokeSolver2D;
        using Core::Simulation::SmokeSource2D;
        using Spec = FluidFlipbookSpec;

        struct Pixel
        {
            double Density = 0.0;
            double Temperature = 0.0;
            double Dx = 0.0;
            double Dy = 0.0;
        };

        bool Fail(AnsiString& error, double time, const char8_t* reason)
        {
            char seconds[64];
            const auto end = std::to_chars(seconds, seconds + sizeof(seconds), time);
            error = reinterpret_cast<const char*>(u8"時刻 ");
            error.append(seconds, static_cast<size_t>(end.ptr - seconds));
            error += reinterpret_cast<const char*>(u8" 秒。");
            error += reinterpret_cast<const char*>(reason);
            return false;
        }

        bool SolverError(AnsiString& error, double time, SmokeResult2D result)
        {
            switch (result)
            {
            case SmokeResult2D::PressureNotConverged:
                return Fail(error, time, u8"圧力が収束しません。pressure.max_iterations を増やすか、"
                                         "pressure.tolerance を大きくしてください。");
            case SmokeResult2D::AllocationFailed:
            case SmokeResult2D::InvalidDimensions:
            case SmokeResult2D::CellCountOverflow:
                return Fail(error, time, u8"格子または画像を確保できません。atlas.frame_width、atlas.frame_height、"
                                         "atlas.cells_per_pixel、atlas.frame_count を小さくしてください。");
            case SmokeResult2D::InvalidConfig:
            case SmokeResult2D::InvalidTimeStep:
                return Fail(error, time, u8"計算の設定が無効です。domain.width_meters、time.max_step_seconds、"
                                         "time.cfl を確認してください。");
            case SmokeResult2D::InvalidSource:
                return Fail(error, time, u8"発生源の設定が無効です。sources の center_meters、radius_meters、"
                                         "start_seconds、end_seconds、noise.rate を確認してください。");
            default:
                return Fail(error, time, u8"数値が計算できる範囲を超えました。buoyancy、turbulence.strength_mps2、"
                                         "sources の velocity_mps、velocity_rate、density_rate、temperature_rate を確認してください。");
            }
        }

        SmokeBoundaryType Boundary(Spec::Boundary edge)
        {
            return edge == Spec::Boundary::Wall ? SmokeBoundaryType::Wall : SmokeBoundaryType::Open;
        }

        SmokeResult2D Initialize(SmokeSolver2D& solver, const Spec& spec, Thread::JobSystem* jobs)
        {
            const auto& a = spec.Atlas;
            const auto& d = spec.Domain;
            const size_t width = a.FrameWidth * a.CellsPerPixel;
            const size_t height = a.FrameHeight * a.CellsPerPixel;
            SmokeConfig2D config;
            config.CellSize = d.WidthMeters / static_cast<double>(width);
            config.Boundaries = {Boundary(d.Left), Boundary(d.Right), Boundary(d.Bottom), Boundary(d.Top)};
            config.CflNumber = spec.Time.Cfl;
            config.MaxTimeStep = spec.Time.MaxStepSeconds;
            config.BuoyancyPerTemperature = spec.Buoyancy.TemperatureMps2;
            config.WeightPerDensity = spec.Buoyancy.DensityMps2;
            config.VorticityConfinement = spec.Vorticity.Confinement;
            config.TurbulenceStrength = spec.Turbulence.StrengthMps2;
            config.TurbulenceScale = spec.Turbulence.ScaleMeters;
            config.TurbulenceRate = spec.Turbulence.Rate;
            // 0 は乱れに、1 以降は記述順に各発生源に割り当てる。
            config.TurbulenceSeed = Random::NvHashCombine(spec.Seed, 0);
            config.DensityDissipation = spec.Dissipation.DensityRate;
            config.TemperatureDissipation = spec.Dissipation.TemperatureRate;
            config.VelocityDissipation = spec.Dissipation.VelocityRate;
            config.PressureTolerance = spec.Pressure.Tolerance;
            config.MaxPressureIterations = spec.Pressure.MaxIterations;
            config.Jobs = jobs;
            const auto status = solver.Initialize(width, height, config);
            if (status != SmokeResult2D::Success)
            {
                return status;
            }

            VariableArray<SmokeSource2D> sources(spec.Sources.size());
            for (size_t i = 0; i < sources.size(); ++i)
            {
                const auto& s = spec.Sources[i];
                auto& target = sources[i];
                target.CenterX = s.CenterMeters.X;
                target.CenterY = s.CenterMeters.Y;
                target.Radius = s.RadiusMeters;
                target.EdgeSoftness = s.EdgeSoftness;
                target.StartTime = s.StartSeconds;
                target.EndTime = s.EndSeconds;
                target.DensityRate = s.DensityRate;
                target.TemperatureRate = s.TemperatureRate;
                target.VelocityX = s.VelocityMps.X;
                target.VelocityY = s.VelocityMps.Y;
                target.VelocityRate = s.VelocityRate;
                target.NoiseAmount = s.Noise.Amount;
                target.NoiseScale = s.Noise.ScaleMeters;
                target.NoiseRate = s.Noise.Rate;
                target.NoiseSeed = Random::NvHashCombine(spec.Seed, static_cast<uint32_t>(i + 1));
            }
            return solver.SetSources(sources);
        }

        constexpr uint64_t StepLimit = 1'000'000;

        double FrameTime(const Spec& spec, uint32_t frame)
        {
            return spec.Time.WarmupSeconds + spec.Time.DurationSeconds * frame / spec.Atlas.FrameCount;
        }

        bool TooManySteps(AnsiString& error, double time)
        {
            return Fail(error, time, u8"計算が 1,000,000 歩を超える見込みです。sources の velocity_mps、"
                                     "time.cfl、time.max_step_seconds、domain.width_meters、"
                                     "atlas.frame_width、atlas.cells_per_pixel を見直してください。");
        }

        bool Advance(SmokeSolver2D& solver, const Spec& spec, uint32_t frame,
                     FluidFlipbookResult& result, AnsiString& error)
        {
            const auto& time = spec.Time;
            const double target = FrameTime(spec, frame);
            const double epsilon = time.DurationSeconds / spec.Atlas.FrameCount * 1.0e-9;
            double remaining = target - solver.GetElapsedTime();
            // 一時的な加速で打ち切らないよう、同じ区間で刻みが小さい状態が続いたときだけ予測で止める。
            constexpr uint32_t EstimateWindow = 64; // 仮の値
            uint32_t shortSteps = 0;
            while (remaining > epsilon)
            {
                if (result.Steps >= StepLimit || shortSteps >= EstimateWindow)
                {
                    return TooManySteps(error, solver.GetElapsedTime());
                }
                const auto step = solver.Step(remaining);
                if (step.Result != SmokeResult2D::Success)
                {
                    return SolverError(error, solver.GetElapsedTime(), step.Result);
                }
                ++result.Steps;
                result.MaxPressureIterations = std::max(result.MaxPressureIterations, step.PressureIterations);
                remaining = target - solver.GetElapsedTime();
                const double budget = static_cast<double>(StepLimit - result.Steps);
                shortSteps = remaining - epsilon > step.TimeStep * budget ? shortSteps + 1 : 0;
            }
            return true;
        }

        void Sample(const SmokeSolver2D& solver, const Spec::AtlasSpec& a, Span<Pixel> frame)
        {
            const auto density = solver.GetDensity();
            const auto temperature = solver.GetTemperature();
            const uint32_t cells = a.CellsPerPixel;
            const double count = cells * cells;
            for (uint32_t y = 0; y < a.FrameHeight; ++y)
            {
                for (uint32_t x = 0; x < a.FrameWidth; ++x)
                {
                    Pixel p;
                    for (uint32_t dy = 0; dy < cells; ++dy)
                    {
                        const size_t row = ((a.FrameHeight - 1 - y) * cells + dy) * solver.GetWidth();
                        for (uint32_t dx = 0; dx < cells; ++dx)
                        {
                            const size_t index = row + x * cells + dx;
                            p.Density += density[index];
                            p.Temperature += temperature[index];
                        }
                    }
                    p.Density /= count;
                    p.Temperature /= count;
                    frame[y * a.FrameWidth + x] = p;
                }
            }
        }

        Pixel Blend(const Pixel& first, const Pixel& later, double weight)
        {
            const double early = weight * first.Density;
            const double late = (1.0 - weight) * later.Density;
            const double density = early + late;
            // 煙がない側の流れに引きずられないよう、両方が空のときだけ時間の重みを使う。
            const double motion = density > 0.0 ? early / density : weight;
            return {density, std::lerp(later.Temperature, first.Temperature, weight),
                    std::lerp(later.Dx, first.Dx, motion), std::lerp(later.Dy, first.Dy, motion)};
        }

        using Frame = VariableArray<Pixel>;

        bool Simulate(SmokeSolver2D& solver, const Spec& spec, VariableArray<Frame>& frames,
                      FluidFlipbookResult& result, AnsiString& error)
        try
        {
            const auto& a = spec.Atlas;
            const uint32_t blend = spec.Loop.bEnabled ? spec.Loop.BlendFrames : 0;
            const uint32_t count = a.FrameCount + blend;
            const size_t pixels = a.FrameWidth * a.FrameHeight;
            const double width = spec.Domain.WidthMeters;
            const double height = width * a.FrameHeight / a.FrameWidth;
            // 繰り返しの先頭は S[N] だけで決まる。S[0] は時刻だけ合わせて読み飛ばす。
            const uint32_t first = blend != 0 ? 1 : 0;
            if (!Advance(solver, spec, 0, result, error) || (first != 0 && !Advance(solver, spec, 1, result, error)))
            {
                return false;
            }

            VariableArray<SmokePoint2D> centers;
            if (count > 1)
            {
                centers.resize(pixels);
                for (uint32_t y = 0; y < a.FrameHeight; ++y)
                {
                    for (uint32_t x = 0; x < a.FrameWidth; ++x)
                    {
                        centers[y * a.FrameWidth + x] = {(x + 0.5) * width / a.FrameWidth,
                                                         (a.FrameHeight - y - 0.5) * height / a.FrameHeight};
                    }
                }
            }

            // S[N] は先頭に直接書き、それ以降は 1 コマ分の領域を使い回す。
            Frame extra;
            for (uint32_t i = first; i < count; ++i)
            {
                const uint32_t index = i % a.FrameCount;
                auto& dest = frames[index];
                auto& frame = i > a.FrameCount ? extra : dest;
                frame.resize(pixels);
                Sample(solver, a, frame);
                if (i + 1 < count || blend != 0)
                {
                    const auto status = solver.SetTracers(centers);
                    if (status != SmokeResult2D::Success)
                    {
                        return SolverError(error, solver.GetElapsedTime(), status);
                    }
                    if (!Advance(solver, spec, i + 1, result, error))
                    {
                        return false;
                    }
                    const auto points = solver.GetTracers();
                    for (size_t p = 0; p < pixels; ++p)
                    {
                        frame[p].Dx = (points[p].X - centers[p].X) / width;
                        frame[p].Dy = (centers[p].Y - points[p].Y) / height;
                    }
                }
                if (i > a.FrameCount)
                {
                    const double weight = static_cast<double>(index) / blend;
                    for (size_t p = 0; p < pixels; ++p)
                    {
                        dest[p] = Blend(dest[p], frame[p], weight);
                    }
                }
            }
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return SolverError(error, solver.GetElapsedTime(), SmokeResult2D::AllocationFailed);
        }

        void FadeEdges(Frame& frame, const Spec::AtlasSpec& a, double fade)
        {
            const double extent = fade * std::min(a.FrameWidth, a.FrameHeight);
            if (extent <= 0.0)
            {
                return;
            }
            for (uint32_t y = 0; y < a.FrameHeight; ++y)
            {
                for (uint32_t x = 0; x < a.FrameWidth; ++x)
                {
                    const auto distance = std::min({x, y, a.FrameWidth - 1 - x, a.FrameHeight - 1 - y});
                    const double t = std::min(1.0, distance / extent);
                    frame[y * a.FrameWidth + x].Density *= t * t * (3.0 - 2.0 * t);
                }
            }
        }

        uint8_t EncodeValue(double value, double maximum)
        {
            if (maximum == 0.0)
            {
                return 0;
            }
            return static_cast<uint8_t>(std::round(255.0 * std::clamp(value / maximum, 0.0, 1.0)));
        }

        float MotionScale(double specified, double maximum)
        {
            if (specified > 0.0)
            {
                return static_cast<float>(specified);
            }
            const double scale = std::max(1.0 / 1024.0, maximum);
            const float rounded = static_cast<float>(scale);
            // 読み側と同じ精度に落とすとき、最大の動きが範囲外に出ないようにする。
            return rounded < scale ? std::nextafter(rounded, std::numeric_limits<float>::infinity()) : rounded;
        }

        uint8_t EncodeMotion(double delta, float scale)
        {
            const double v = std::clamp(delta / scale, -1.0, 1.0);
            return static_cast<uint8_t>(128.0 + std::round(127.0 * v));
        }

        size_t Offset(const Spec::AtlasSpec& a, uint32_t frame, size_t pixel)
        {
            const size_t x = (frame % a.Columns) * a.FrameWidth + pixel % a.FrameWidth;
            const size_t y = (frame / a.Columns) * a.FrameHeight + pixel / a.FrameWidth;
            return 3 * (y * a.FrameWidth * a.Columns + x);
        }

        bool EncodeDensityTemperature(const Spec& spec, VariableArray<Frame>& frames, double time,
                                      FluidFlipbookResult& result, AnsiString& error)
        {
            const auto& a = spec.Atlas;
            const auto& output = spec.Output;
            for (auto& frame : frames)
            {
                FadeEdges(frame, a, output.EdgeFade);
                for (const auto& p : frame)
                {
                    if (!std::isfinite(p.Density) || !std::isfinite(p.Temperature) ||
                        !std::isfinite(p.Dx) || !std::isfinite(p.Dy))
                    {
                        return SolverError(error, time, SmokeResult2D::NumericalFailure);
                    }
                    result.DensityMax = std::max(result.DensityMax, p.Density);
                    result.TemperatureMax = std::max(result.TemperatureMax, p.Temperature);
                }
            }
            if (output.DensityMax > 0.0)
            {
                result.DensityMax = output.DensityMax;
            }
            if (output.TemperatureMax > 0.0)
            {
                result.TemperatureMax = output.TemperatureMax;
            }

            auto& main = result.DensityTemperature;
            main.Width = a.Columns * a.FrameWidth;
            main.Height = a.Rows * a.FrameHeight;
            main.Rgb.resize(3 * main.Width * main.Height);
            bool bVisible = false;
            for (uint32_t i = 0; i < a.FrameCount; ++i)
            {
                for (size_t j = 0; j < frames[i].size(); ++j)
                {
                    const Pixel& p = frames[i][j];
                    const size_t offset = Offset(a, i, j);
                    main.Rgb[offset] = EncodeValue(p.Density, result.DensityMax);
                    main.Rgb[offset + 1] = EncodeValue(p.Temperature, result.TemperatureMax);
                    bVisible |= main.Rgb[offset] != 0;
                    result.ClippedDensity += p.Density > result.DensityMax;
                    result.ClippedTemperature += p.Temperature > result.TemperatureMax;
                }
            }
            if (!bVisible)
            {
                return Fail(error, time, u8"全コマで密度の画素値が 0 です。sources の位置、density_rate、発生期間と"
                                         " output.density_max、output.edge_fade を確認してください。");
            }
            return true;
        }

        bool EncodeDisplacements(const Spec& spec, const VariableArray<Frame>& frames, double time,
                                 FluidFlipbookResult& result, AnsiString& error)
        {
            const auto& a = spec.Atlas;
            const auto& output = spec.Output;
            const auto& main = result.DensityTemperature;
            // 再生時に見えるかどうかは丸めた後の密度で決まる。
            const auto isVisible = [&](uint32_t frame, size_t pixel)
            {
                const uint32_t next = frame + 1 < a.FrameCount ? frame + 1 : (spec.Loop.bEnabled ? 0 : frame);
                return main.Rgb[Offset(a, frame, pixel)] != 0 || main.Rgb[Offset(a, next, pixel)] != 0;
            };
            double maxX = 0.0;
            double maxY = 0.0;
            for (uint32_t i = 0; i < a.FrameCount; ++i)
            {
                for (size_t j = 0; j < frames[i].size(); ++j)
                {
                    if (isVisible(i, j))
                    {
                        maxX = std::max(maxX, std::abs(frames[i][j].Dx));
                        maxY = std::max(maxY, std::abs(frames[i][j].Dy));
                    }
                }
            }
            if ((output.MotionScale.X == 0.0 && maxX > 4.0) || (output.MotionScale.Y == 0.0 && maxY > 4.0))
            {
                return Fail(error, time, u8"output.motion_scale の自動値が 4 を超えます。atlas.frame_count を増やすか、"
                                         "sources の velocity_mps を下げてください。");
            }
            result.MotionScaleX = MotionScale(output.MotionScale.X, maxX);
            result.MotionScaleY = MotionScale(output.MotionScale.Y, maxY);
            if (result.MotionScaleX <= 0.0f || result.MotionScaleY <= 0.0f)
            {
                return Fail(error, time, u8"output.motion_scale が小さすぎます。値を大きくするか、0 で自動指定してください。");
            }

            auto& motion = result.Motion;
            motion.Width = main.Width;
            motion.Height = main.Height;
            motion.Rgb.resize(main.Rgb.size());
            for (uint32_t i = 0; i < a.Columns * a.Rows; ++i)
            {
                for (size_t j = 0; j < a.FrameWidth * a.FrameHeight; ++j)
                {
                    const size_t offset = Offset(a, i, j);
                    if (i >= a.FrameCount)
                    {
                        motion.Rgb[offset] = motion.Rgb[offset + 1] = 128;
                        continue;
                    }
                    const auto& p = frames[i][j];
                    motion.Rgb[offset] = EncodeMotion(p.Dx, result.MotionScaleX);
                    motion.Rgb[offset + 1] = EncodeMotion(p.Dy, result.MotionScaleY);
                    if ((std::abs(p.Dx) > result.MotionScaleX || std::abs(p.Dy) > result.MotionScaleY) && isVisible(i, j))
                    {
                        ++result.ClippedMotion;
                    }
                }
            }
            return true;
        }
    }

    bool BakeFluidFlipbook(const FluidFlipbookSpec& spec, Thread::JobSystem* jobs,
                           FluidFlipbookResult& out, AnsiString& error)
    {
        error.clear();
        double time = 0.0;
        try
        {
            const auto& a = spec.Atlas;
            // 直接組み立てた記述でも、配列の大きさと添字が版 1 の上限を超えないようにする。
            if (!a.Columns || !a.Rows || !a.FrameWidth || !a.FrameHeight || !a.CellsPerPixel || !a.FrameCount ||
                a.FrameCount > static_cast<uint64_t>(a.Columns) * a.Rows ||
                a.FrameWidth > 8192 / a.Columns || a.FrameHeight > 8192 / a.Rows ||
                std::max(a.FrameWidth, a.FrameHeight) > 4096 / a.CellsPerPixel)
            {
                return Fail(error, time, u8"atlas の格子と画像の大きさ、frame_count を確認してください。");
            }
            if (!(spec.Time.DurationSeconds > 0.0) || (spec.Loop.bEnabled &&
                (spec.Loop.BlendFrames < Spec::LoopSpec::MinBlendFrames(a.FrameCount) ||
                 spec.Loop.BlendFrames > a.FrameCount)))
            {
                return Fail(error, time, u8"time.duration_seconds と loop.blend_frames を確認してください。");
            }
            const uint32_t last = spec.Loop.bEnabled ? a.FrameCount + spec.Loop.BlendFrames : a.FrameCount - 1;
            if (FrameTime(spec, last) > spec.Time.MaxStepSeconds * StepLimit + spec.Time.DurationSeconds * 1.0e-9)
            {
                return TooManySteps(error, time);
            }

            FluidFlipbookResult result;
            result.FramesPerSecond = static_cast<float>(spec.Atlas.FrameCount / spec.Time.DurationSeconds);
            VariableArray<Frame> frames(spec.Atlas.FrameCount);
            {
                // 画像を確保する前に計算格子を解放する。
                SmokeSolver2D solver;
                const auto status = Initialize(solver, spec, jobs);
                if (status != SmokeResult2D::Success)
                {
                    return SolverError(error, time, status);
                }
                if (!Simulate(solver, spec, frames, result, error))
                {
                    return false;
                }
                time = solver.GetElapsedTime();
            }
            if (!EncodeDensityTemperature(spec, frames, time, result, error) ||
                !EncodeDisplacements(spec, frames, time, result, error))
            {
                return false;
            }
            out = std::move(result);
            return true;
        }
        catch (const std::bad_alloc&)
        {
            return SolverError(error, time, SmokeResult2D::AllocationFailed);
        }
    }
}

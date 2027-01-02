// 液体を各コマの時刻まで進め、表面の位置と速度を nvvat に記録する。
#include "FluidLiquidBaker.h"

#include "Asset/CookedMeshSequenceWriter.h"
#include "FluidLiquidSpec.h"
#include "LiquidSurfaceField.h"
#include "LiquidSurfaceMesh.h"
#include "MeshSequenceSpec.h"
#include "TerrainLayers/TerrainSpecInput.h"
#include "Thread/JobSystem.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Asset = Core::Asset;
        namespace Format = Asset::CookedMeshSequenceFormatV0;
        namespace Simulation = Core::Simulation;
        using Core::Container::AnsiString;
        using Core::Container::VariableArray;
        using MeshSequenceDetail::Decimal;
        using Simulation::LiquidResult;
        using Simulation::LiquidSolver;
        using Simulation::LiquidVector3;
        using Shape = FluidLiquidObstacle::EShape;

        AnsiString Number(double value)
        {
            char digits[32];
            const auto end = std::to_chars(digits, digits + sizeof(digits), value);
            AnsiString text;
            text.append(digits, static_cast<size_t>(end.ptr - digits));
            return text;
        }

        LiquidVector3 Difference(const LiquidVector3& a, const LiquidVector3& b)
        {
            return {a.X - b.X, a.Y - b.Y, a.Z - b.Z};
        }

        double Dot(const LiquidVector3& a, const LiquidVector3& b)
        {
            return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        }

        LiquidVector3 Cross(const LiquidVector3& a, const LiquidVector3& b)
        {
            return {a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X};
        }

        LiquidVector3 Divide(const LiquidVector3& v, double scale)
        {
            return {v.X / scale, v.Y / scale, v.Z / scale};
        }

        LiquidVector3 ScaledDirection(const LiquidVector3& v)
        {
            return Divide(v, std::max({std::abs(v.X), std::abs(v.Y), std::abs(v.Z)}));
        }

        struct BoxAxes
        {
            LiquidVector3 X, Y, Z;

            BoxAxes(const LiquidVector3& direction, const LiquidVector3& up)
            {
                // 源と遮る物で、ほぼ平行なときの補助軸まで LiquidSeeding の規則にそろえる。
                const auto d = ScaledDirection(direction);
                Z = Divide(d, std::sqrt(Dot(d, d)));
                auto x = Cross(ScaledDirection(up), Z);
                double length = std::hypot(x.X, x.Y, x.Z);
                constexpr double ParallelTolerance = 1.0e-12;
                if (length < ParallelTolerance)
                {
                    const auto axis = std::abs(Z.Y) <= std::abs(Z.X) ? LiquidVector3{0, 1, 0} : LiquidVector3{1, 0, 0};
                    x = Cross(axis, Z);
                    length = std::hypot(x.X, x.Y, x.Z);
                }
                X = Divide(x, length);
                Y = Cross(Z, X);
            }
        };

        double BoxDistance(const LiquidVector3& local, const LiquidVector3& half)
        {
            const double x = std::abs(local.X) - half.X;
            const double y = std::abs(local.Y) - half.Y;
            const double z = std::abs(local.Z) - half.Z;
            // 外では面までの距離の最大値だけでは角や辺までの距離にならない。
            return std::min(0.0, std::max({x, y, z})) +
                   std::hypot(std::max(x, 0.0), std::max(y, 0.0), std::max(z, 0.0));
        }

        struct Obstacle
        {
            const FluidLiquidObstacle& Spec;
            BoxAxes Axes;
            LiquidVector3 Axis;
            double Length = 0.0;

            explicit Obstacle(const FluidLiquidObstacle& spec)
                : Spec(spec), Axes(spec.Direction, spec.Up)
            {
                if (spec.Shape == Shape::Capsule)
                {
                    const auto segment = Difference(spec.End, spec.Start);
                    Length = std::hypot(segment.X, segment.Y, segment.Z);
                    if (Length > 0.0)
                    {
                        Axis = Divide(segment, Length);
                    }
                }
            }

            static double Distance(void* context, const LiquidVector3& p)
            {
                const auto& obstacle = *static_cast<const Obstacle*>(context);
                const auto& spec = obstacle.Spec;
                if (spec.Shape == Shape::Capsule)
                {
                    // 両端が一致したときは軸が 0 なので、始点を中心とする球になる。
                    const auto d = Difference(p, spec.Start);
                    const auto& axis = obstacle.Axis;
                    const double t = std::clamp(Dot(d, axis), 0.0, obstacle.Length);
                    return std::hypot(d.X - t * axis.X, d.Y - t * axis.Y, d.Z - t * axis.Z) - spec.Radius;
                }
                const auto d = Difference(p, spec.Center);
                if (spec.Shape == Shape::Sphere)
                {
                    return std::hypot(d.X, d.Y, d.Z) - spec.Radius;
                }
                const auto& axes = obstacle.Axes;
                return BoxDistance({Dot(d, axes.X), Dot(d, axes.Y), Dot(d, axes.Z)}, spec.HalfExtents);
            }
        };

        bool OutsideDomain(const Simulation::LiquidSource& source, const Simulation::LiquidSolverConfig& config)
        {
            const double halfCell = config.CellSize * 0.5;
            const LiquidVector3 half{halfCell * config.CellCountX, halfCell * config.CellCountY,
                                     halfCell * config.CellCountZ};
            const auto offset = Difference(Difference(source.Center, config.Origin), half);
            if (source.Shape == Simulation::LiquidSourceShape::Sphere)
            {
                return BoxDistance(offset, half) > source.Radius;
            }

            // どちらかの面の法線か、両方の辺に垂直な軸で投影が離れれば、箱は重ならない。
            const BoxAxes axes(source.Direction, source.Up);
            const auto& extent = source.HalfExtents;
            const auto separated = [&](const LiquidVector3& axis)
            {
                const double domainRadius = half.X * std::abs(axis.X) + half.Y * std::abs(axis.Y) +
                                            half.Z * std::abs(axis.Z);
                const double boxRadius = extent.X * std::abs(Dot(axes.X, axis)) +
                                         extent.Y * std::abs(Dot(axes.Y, axis)) +
                                         extent.Z * std::abs(Dot(axes.Z, axis));
                return std::abs(Dot(offset, axis)) > domainRadius + boxRadius;
            };
            constexpr LiquidVector3 WorldAxes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
            for (const auto& axis : WorldAxes)
            {
                if (separated(axis) || separated(Cross(axis, axes.X)) || separated(Cross(axis, axes.Y)) ||
                    separated(Cross(axis, axes.Z)))
                {
                    return true;
                }
            }
            return separated(axes.X) || separated(axes.Y) || separated(axes.Z);
        }

        LiquidResult Initialize(const FluidLiquidSpec& spec, LiquidSolver& solver, MeshSequenceCookResult& result)
        {
            const auto initialized = solver.Initialize(spec.Solver);
            if (initialized != LiquidResult::Success)
            {
                return initialized;
            }
            const auto sources = solver.SetSources(spec.Sources);
            if (sources != LiquidResult::Success)
            {
                return sources;
            }
            for (size_t i = 0; i < spec.Sources.size(); ++i)
            {
                if (OutsideDomain(spec.Sources[i], spec.Solver))
                {
                    result.Warnings.push_back("sources[" + Decimal(i) + "] は計算領域と重なりません。");
                }
            }

            // 距離関数が参照する要素を SetObstacles が終わるまで移動させない。
            VariableArray<Obstacle> shapes;
            VariableArray<Simulation::LiquidObstacle> obstacles;
            shapes.reserve(spec.Obstacles.size());
            for (size_t i = 0; i < spec.Obstacles.size(); ++i)
            {
                const auto& item = spec.Obstacles[i];
                const auto& half = item.HalfExtents;
                const double thickness = item.Shape == Shape::Box ? std::min({half.X, half.Y, half.Z}) : item.Radius;
                if (thickness < spec.Solver.CellSize)
                {
                    result.Warnings.push_back("obstacles[" + Decimal(i) +
                        "] の厚さが升目 2 つ分に満たないため、穴が開くことがあります。");
                }
                auto& shape = shapes.emplace_back(item);
                if (!std::isfinite(shape.Length))
                {
                    return LiquidResult::InvalidObstacle;
                }
                obstacles.push_back({Obstacle::Distance, &shape});
            }
            return solver.SetObstacles(obstacles);
        }

        bool FrameError(uint32_t index, double seconds, AnsiString& error)
        {
            error = "コマ " + Decimal(index) + "（計算時刻 " + Number(seconds) + " 秒）: " + error;
            return false;
        }

        bool MakeMesh(const FluidLiquidSpec& spec, const LiquidSolver& solver, LiquidSurfaceMesh& mesh, AnsiString& error)
        {
            if (solver.GetParticleCount() == 0)
            {
                return true;
            }
            LiquidSurfaceFieldSettings settings;
            settings.LatticeOrigin = spec.Solver.Origin;
            settings.SolverCellSize = spec.Solver.CellSize;
            settings.SamplesPerCell = spec.Surface.SamplesPerCell;
            settings.KernelRadiusCells = spec.Surface.KernelRadiusCells;
            settings.ParticleRadiusCells = spec.Surface.ParticleRadiusCells;
            settings.SmoothingIterations = spec.Surface.SmoothingIterations;
            settings.Jobs = spec.Solver.Jobs;

            LiquidSurfaceField field;
            if (!BuildLiquidSurfaceField(solver.GetParticlePositions(), solver.GetParticleVelocities(),
                                         settings, field, error))
            {
                return false;
            }
            return BuildLiquidSurfaceMesh({field.GetGrid(), field.WeightedVelocity, field.VelocityWeight},
                                          {spec.MaxTriangles, settings.Jobs}, mesh, error);
        }

        uint64_t OutputBytes(const LiquidSurfaceMesh& mesh)
        {
            // 各コマの末尾の余白まで含めて、書き出し前に上限を調べる。
            const uint64_t size = mesh.Vertices.size() * Format::VertexStride +
                                  mesh.Indices.size() / 3 * Format::TriangleStride;
            constexpr uint64_t Mask = Format::FrameAlignment - 1;
            return Format::FrameRecordSize + ((size + Mask) & ~Mask);
        }

        struct FrameWarnings
        {
            uint32_t Unconverged = 0;
            uint64_t Dropped = 0;
            uint32_t Simplified = 0;
            double MaxError = 0.0;
            VariableArray<uint32_t> Empty;

            void AppendTo(MeshSequenceCookResult& result) const
            {
                if (Unconverged != 0)
                {
                    result.Warnings.push_back(Decimal(Unconverged) + " コマで圧力が収束しませんでした。");
                }
                if (Dropped != 0)
                {
                    result.Warnings.push_back("粒の総数が上限に達したため、粒を " + Decimal(Dropped) + " 個追加できませんでした。");
                }
                if (Simplified != 0)
                {
                    result.Warnings.push_back(Decimal(Simplified) + " コマのメッシュを簡略化しました。最大誤差は " +
                                              Number(MaxError) + " m です。");
                }
                if (!Empty.empty())
                {
                    MeshSequenceDetail::AppendRanges(result.Warnings.emplace_back(), "空のコマ", Empty);
                }
            }
        };

        bool Bake(const FluidLiquidSpec& spec, const FluidLiquidFrameCallback& onFrame,
                  MeshSequenceCookResult& result, AnsiString& error)
        {
            LiquidSolver solver;
            const auto initialized = Initialize(spec, solver, result);
            if (initialized != LiquidResult::Success)
            {
                error = AnsiString("液体の計算を開始できません。") + GetLiquidResultName(initialized);
                return FrameError(0, 0.0, error);
            }

            result.bHasVelocity = true;
            result.AppliedScale = 1.0;
            Asset::CookedMeshSequenceWriter writer({spec.FpsNumerator, spec.FpsDenominator, spec.Material, true});
            FrameWarnings warnings;
            uint64_t bytes = Format::HeaderSize;
            for (uint32_t i = 0; i < spec.FrameCount; ++i)
            {
                const double target = spec.WarmupSeconds + static_cast<double>(i) * spec.FpsDenominator / spec.FpsNumerator;
                const double duration = target - solver.GetElapsedTime();
                // 時刻 0 にはまだ粒がない。Advance は正の時間だけを受け付ける。
                if (i != 0 || duration != 0.0)
                {
                    const auto step = solver.Advance(duration);
                    if (step.Result != LiquidResult::Success)
                    {
                        error = AnsiString("液体の計算を進められません。") + GetLiquidResultName(step.Result);
                        return FrameError(i, solver.GetElapsedTime(), error);
                    }
                    warnings.Unconverged += !step.bPressureConverged;
                    warnings.Dropped += step.DroppedCount;
                }

                LiquidSurfaceMesh mesh;
                if (!MakeMesh(spec, solver, mesh, error))
                {
                    return FrameError(i, target, error);
                }
                const FluidLiquidFrameReport report{i, target, solver.GetParticleCount(),
                    static_cast<uint32_t>(mesh.Vertices.size()), static_cast<uint32_t>(mesh.Indices.size() / 3),
                    mesh.SourceTriangleCount, OutputBytes(mesh)};
                bytes += report.OutputBytes;
                if (bytes > spec.MaxOutputBytes)
                {
                    error = "nvvat の合計 " + Decimal(bytes) + " バイトが上限 " +
                            Decimal(spec.MaxOutputBytes) + " バイトを超えます。";
                    return FrameError(i, target, error);
                }
                const auto added = writer.AddFrame(mesh.Vertices, mesh.Indices);
                if (!added.Succeeded())
                {
                    error = AnsiString("メッシュを記録できません。") + GetCookedMeshSequenceWriteStatusName(added.Status);
                    if (added.Element != Asset::CookedMeshSequenceNoElement)
                    {
                        error += "（要素 " + Decimal(added.Element) + "）";
                    }
                    return FrameError(i, target, error);
                }
                if (mesh.Vertices.empty())
                {
                    warnings.Empty.push_back(i);
                }
                if (mesh.SourceTriangleCount > spec.MaxTriangles)
                {
                    ++warnings.Simplified;
                    warnings.MaxError = std::max(warnings.MaxError, static_cast<double>(mesh.SimplifyErrorMeters));
                }
                result.MaxVertexCount = std::max(result.MaxVertexCount, report.VertexCount);
                result.MaxTriangleCount = std::max(result.MaxTriangleCount, report.TriangleCount);
                if (onFrame)
                {
                    onFrame(report);
                }
            }
            result.FrameCount = writer.GetFrameCount();
            result.EmptyFrameCount = static_cast<uint32_t>(warnings.Empty.size());
            if (result.EmptyFrameCount == result.FrameCount)
            {
                error = "すべてのコマが空です。源の位置と放出時刻、助走の長さを見直してください。";
                return FrameError(result.FrameCount - 1, solver.GetElapsedTime(), error);
            }
            const auto status = writer.Finish(result.Bytes);
            if (status != Asset::CookedMeshSequenceWriteStatus::Success)
            {
                error = AnsiString("メッシュ列を書き出せません。") + GetCookedMeshSequenceWriteStatusName(status);
                return FrameError(result.FrameCount - 1, solver.GetElapsedTime(), error);
            }
            warnings.AppendTo(result);
            return true;
        }
    } // namespace

    bool BakeFluidLiquidSpecFile(const std::filesystem::path& specPath, uint32_t threads,
                                 const FluidLiquidFrameCallback& onFrame, MeshSequenceCookResult& out, AnsiString& error)
    {
        if (threads > 64)
        {
            error = "スレッド数には 1〜64 または自動設定の 0 を指定してください。";
            return false;
        }
        if (threads == 0)
        {
            threads = std::clamp(Thread::Thread::GetHardwareConcurrency(), 1u, 64u);
        }

        FluidLiquidSpec spec;
        VariableArray<uint8_t> bytes;
        if (!TerrainSpecInput::ReadBinary(specPath, bytes, error) || !ParseFluidLiquidSpec(bytes, spec, error))
        {
            error = "液体の記述「" + TerrainSpecInput::DescribePath(specPath) + "」を読み込めません。" + error;
            return false;
        }
        MeshSequenceCookResult result;
        result.InputFiles.push_back(specPath);
        // メッシュ列と同じく、版を下位バイトから 8 バイト、次に記述の長さと全バイトを加える。
        constexpr uint8_t BakeVersion[8] = {2};
        result.SourceHash = Asset::ComputeAssetPackagePayloadHash(BakeVersion, sizeof(BakeVersion));
        TerrainSpecInput::HashFile(result.SourceHash, spec.SourceBytes);

        struct Workers
        {
            Thread::JobSystem* Jobs = nullptr;

            ~Workers()
            {
                if (Jobs)
                {
                    Jobs->Shutdown();
                }
            }
        } workers;
        if (threads > 1)
        {
            workers.Jobs = &Thread::JobSystem::Get();
            workers.Jobs->Initialize(threads - 1);
            spec.Solver.Jobs = workers.Jobs;
        }
        if (!Bake(spec, onFrame, result, error))
        {
            return false;
        }
        out = std::move(result);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

#include "Rendering/GasSimulationTypes.h"
#include "Container/UnorderedMap.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        template<typename T, size_t N>
        bool AllFinite(const T (&values)[N])
        {
            return std::all_of(values, values + N, [](T value) { return std::isfinite(value); });
        }

        double Dot(const double a[3], const float b[3])
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }

        bool PrepareAxes(const GasDomainDesc& source, GasDomainDesc& target)
        {
            if (!AllFinite(source.AxisU) || !AllFinite(source.AxisV))
            {
                return false;
            }

            // 正規化前に倍精度で外積を取り、平行な軸と長さ 0 の軸を同時に除く。
            const double u[] = {source.AxisU[0], source.AxisU[1], source.AxisU[2]};
            const auto& v = source.AxisV;
            const double normal[] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                u[0] * v[1] - u[1] * v[0]};
            const double normalLength = std::hypot(normal[0], normal[1], normal[2]);
            if (normalLength == 0.0)
            {
                return false;
            }

            const double lengthU = std::sqrt(Dot(u, source.AxisU));
            // float への丸めの範囲で直交する単位軸は、繰り返し整えても値が動かないように残す。
            constexpr double tolerance = std::numeric_limits<float>::epsilon();
            if (std::abs(lengthU - 1.0) <= tolerance && std::abs(normalLength - 1.0) <= tolerance &&
                std::abs(Dot(u, v)) <= tolerance)
            {
                std::copy_n(source.AxisU, 3, target.AxisU);
                std::copy_n(source.AxisV, 3, target.AxisV);
                return true;
            }

            // (U × V) × U は V のうち U と直交する成分と同じ向きになる。
            for (size_t i = 0; i < 3; ++i)
            {
                const size_t j = (i + 1) % 3;
                const size_t k = (i + 2) % 3;
                target.AxisU[i] = static_cast<float>(u[i] / lengthU);
                target.AxisV[i] = static_cast<float>((normal[j] * u[k] - normal[k] * u[j]) / (normalLength * lengthU));
            }
            return true;
        }

        uint32_t Resolution(uint32_t value)
        {
            const uint32_t size = std::clamp(value, GasSimulationMinResolution, GasSimulationMaxResolution);
            return (size + GridSimulationGroupSize - 1u) / GridSimulationGroupSize * GridSimulationGroupSize;
        }

        GridSimulationSettings GridSettings(const GasDomainDesc& desc)
        {
            const auto& s = desc.Settings;
            GridSimulationSettings result;
            result.bEnabled = s.bEnabled;
            result.FixedStepSeconds = s.FixedStepSeconds;
            result.MaxStepsPerFrame = s.MaxStepsPerFrame;
            result.TimeScale = s.TimeScale;
            // 世界の上向き (+Y) と各軸の内積は、各軸の Y 成分に等しい。
            result.Params[0] = desc.AxisU[1];
            result.Params[1] = desc.AxisV[1];
            result.Params[2] = s.DensityWeight;
            result.Params[3] = s.TemperatureLift;
            result.Params[4] = s.VorticityStrength;
            result.Params[5] = s.DensityDecayPerSecond;
            result.Params[6] = s.TemperatureDecayPerSecond;
            result.Params[7] = s.VelocityDecayPerSecond;
            result.Params[8] = s.MacCormackStrength;
            result.Params[9] = s.PressureWarmStart;
            result.Params[10] = s.MaxSpeedMetersPerSecond;
            result.Params[11] = static_cast<float>((s.bClosedMinU ? 1u : 0u) | (s.bClosedMaxU ? 2u : 0u) |
                (s.bClosedMinV ? 4u : 0u) | (s.bClosedMaxV ? 8u : 0u));
            return result;
        }

        template<typename T>
        T FiniteOr(T value, T fallback)
        {
            return std::isfinite(value) ? value : fallback;
        }

        void SanitizeSettings(GasDomainDesc& desc)
        {
            const auto grid = SanitizeGridSimulationSettings(GridSettings(desc));
            const GasSimulationSettings defaults;
            auto& s = desc.Settings;
            s.FixedStepSeconds = grid.FixedStepSeconds;
            s.MaxStepsPerFrame = grid.MaxStepsPerFrame;
            s.TimeScale = grid.TimeScale;
            s.PressureIterations = std::clamp(s.PressureIterations, 1u, GridSimulationMaxStageIterations);
            s.PressureWarmStart = std::clamp(FiniteOr(s.PressureWarmStart, defaults.PressureWarmStart), 0.0f, 0.99f);
            s.MacCormackStrength = std::clamp(FiniteOr(s.MacCormackStrength, defaults.MacCormackStrength), 0.0f, 1.0f);
            s.DensityWeight = std::max(FiniteOr(s.DensityWeight, defaults.DensityWeight), 0.0f);
            s.TemperatureLift = std::max(FiniteOr(s.TemperatureLift, defaults.TemperatureLift), 0.0f);
            s.VorticityStrength = std::max(FiniteOr(s.VorticityStrength, defaults.VorticityStrength), 0.0f);
            s.DensityDecayPerSecond = std::max(FiniteOr(s.DensityDecayPerSecond, defaults.DensityDecayPerSecond), 0.0f);
            s.TemperatureDecayPerSecond = std::max(FiniteOr(s.TemperatureDecayPerSecond, defaults.TemperatureDecayPerSecond), 0.0f);
            s.VelocityDecayPerSecond = std::max(FiniteOr(s.VelocityDecayPerSecond, defaults.VelocityDecayPerSecond), 0.0f);
            s.MaxSpeedMetersPerSecond = std::clamp(FiniteOr(s.MaxSpeedMetersPerSecond, defaults.MaxSpeedMetersPerSecond),
                0.1f, 1000.0f);
        }

        bool SanitizeInput(GasSource& source, float maxSpeed)
        {
            if (!AllFinite(source.PositionMeters) || !AllFinite(source.VelocityMetersPerSecond) ||
                !std::isfinite(source.RadiusMeters) || source.RadiusMeters <= 0.0f ||
                !std::isfinite(source.Density) || !std::isfinite(source.TemperatureDeltaKelvin) ||
                !std::isfinite(source.VelocityRatePerSecond) || !std::isfinite(source.DensityRatePerSecond) ||
                !std::isfinite(source.TemperatureRatePerSecond) || !std::isfinite(source.EdgeSoftness))
            {
                return false;
            }

            // 16 ビット浮動小数点の格子で値があふれないように設けた上限は仮の値。
            for (float& speed : source.VelocityMetersPerSecond)
            {
                speed = std::clamp(speed, -maxSpeed, maxSpeed);
            }
            source.Density = std::clamp(source.Density, 0.0f, 1000.0f);
            source.TemperatureDeltaKelvin = std::clamp(source.TemperatureDeltaKelvin, -5000.0f, 5000.0f);
            source.VelocityRatePerSecond = std::clamp(source.VelocityRatePerSecond, 0.0f, 1000.0f);
            source.DensityRatePerSecond = std::clamp(source.DensityRatePerSecond, 0.0f, 1000.0f);
            source.TemperatureRatePerSecond = std::clamp(source.TemperatureRatePerSecond, 0.0f, 1000.0f);
            source.EdgeSoftness = std::clamp(source.EdgeSoftness, 0.0f, 1.0f);
            return true;
        }

        bool SanitizeInput(GasObstacle& obstacle, float maxSpeed)
        {
            // 使わない寸法を先に既定値へ戻し、指定した形の寸法だけを検査する。
            const GasObstacle defaults;
            if (obstacle.Shape == GasObstacleShape::Box)
            {
                obstacle.RadiusMeters = defaults.RadiusMeters;
            }
            else
            {
                std::copy_n(defaults.HalfSizeMeters, 2, obstacle.HalfSizeMeters);
            }
            if ((obstacle.Shape != GasObstacleShape::Circle && obstacle.Shape != GasObstacleShape::Box) ||
                !AllFinite(obstacle.PositionMeters) || !AllFinite(obstacle.VelocityMetersPerSecond) ||
                !std::isfinite(obstacle.RadiusMeters) || obstacle.RadiusMeters <= 0.0f ||
                !AllFinite(obstacle.HalfSizeMeters) || obstacle.HalfSizeMeters[0] <= 0.0f || obstacle.HalfSizeMeters[1] <= 0.0f ||
                !std::isfinite(obstacle.RotationRadians) || !std::isfinite(obstacle.AngularVelocityRadiansPerSecond))
            {
                return false;
            }
            for (float& speed : obstacle.VelocityMetersPerSecond)
            {
                speed = std::clamp(speed, -maxSpeed, maxSpeed);
            }
            return true;
        }

        template<typename T>
        void CollectInputs(const Container::VariableArray<T>& inputs, Container::VariableArray<T>& out,
            size_t limit, float maxSpeed)
        {
            out.reserve(std::min(inputs.size(), limit));
            for (auto input : inputs)
            {
                if (SanitizeInput(input, maxSpeed))
                {
                    out.push_back(input);
                    if (out.size() == limit)
                    {
                        break;
                    }
                }
            }
        }
    } // 無名名前空間

    GasSimulationSanitizeResult SanitizeGasSimulationScene(const GasSimulationScene& in, GasSimulationScene& out)
    {
        GasSimulationScene scene;
        scene.Limits.MaxActiveDomains = std::min(in.Limits.MaxActiveDomains, GridSimulationMaxDomains);
        scene.Limits.MaxDistanceMeters = std::max(FiniteOr(in.Limits.MaxDistanceMeters, scene.Limits.MaxDistanceMeters), 0.0);
        scene.Limits.HysteresisRatio = std::clamp(FiniteOr(in.Limits.HysteresisRatio, scene.Limits.HysteresisRatio), 0.0, 0.9);

        // 同名の指定が出そろうまで、源と遮る物はコピーしない。
        GasSimulationSanitizeResult result;
        Container::UnorderedMap<Identity, size_t, Identity::Hasher> indices;
        Container::VariableArray<const GasDomainDesc*> selected;
        indices.reserve(in.Domains.size());
        selected.reserve(in.Domains.size());
        scene.Domains.reserve(in.Domains.size());
        for (const auto& source : in.Domains)
        {
            result.DroppedSources += source.Sources.size();
            result.DroppedObstacles += source.Obstacles.size();
            GasDomainDesc domain;
            if (!source.Name.IsValid() || !AllFinite(source.CenterMeters) || !PrepareAxes(source, domain))
            {
                continue;
            }
            const auto [it, inserted] = indices.try_emplace(source.Name, scene.Domains.size());
            domain.Name = source.Name;
            if (inserted)
            {
                selected.push_back(&source);
                scene.Domains.push_back(std::move(domain));
            }
            else
            {
                selected[it->second] = &source;
                scene.Domains[it->second] = std::move(domain);
            }
        }

        result.DroppedDomains = in.Domains.size() - scene.Domains.size();
        for (size_t i = 0; i < scene.Domains.size(); ++i)
        {
            const auto& source = *selected[i];
            auto& domain = scene.Domains[i];
            domain.Width = Resolution(source.Width);
            domain.Height = Resolution(source.Height);
            if (std::isfinite(source.CellSizeMeters) && source.CellSizeMeters > 0.0f)
            {
                domain.CellSizeMeters = std::clamp(source.CellSizeMeters, 0.001f, 100.0f);
            }
            std::copy_n(source.CenterMeters, 3, domain.CenterMeters);
            domain.ResetSerial = source.ResetSerial;
            domain.Settings = source.Settings;
            SanitizeSettings(domain);
            const float maxSpeed = domain.Settings.MaxSpeedMetersPerSecond;
            CollectInputs(source.Sources, domain.Sources, GasSimulationMaxSources, maxSpeed);
            CollectInputs(source.Obstacles, domain.Obstacles, GasSimulationMaxObstacles, maxSpeed);
            result.DroppedSources -= domain.Sources.size();
            result.DroppedObstacles -= domain.Obstacles.size();
        }
        out = std::move(scene);
        return result;
    }

    Identity GetGasGridDomainName(Identity name)
    {
        return Identity("Gas." + name.ToString());
    }

    GridSimulationDomainDesc BuildGasGridDomain(const GasDomainDesc& desc, uint32_t pressureIterations)
    {
        GridSimulationDomainDesc grid;
        grid.Name = GetGasGridDomainName(desc.Name);
        grid.Width = desc.Width;
        grid.Height = desc.Height;
        grid.CellSizeMeters = desc.CellSizeMeters;
        grid.bWorldWindow = false;
        grid.bRequireInputEachUpdate = true;
        grid.MaxInputs = GasSimulationMaxSources + GasSimulationMaxObstacles;
        grid.DefaultSettings = GridSettings(desc);

        uint32_t shift = GridSimulationMaxDownsampleShift;
        while (shift > 0 && (std::min(desc.Width, desc.Height) >> shift) < GridSimulationMinResolution)
        {
            --shift;
        }

        using Format = GridSimulationFormat;
        constexpr Identity velocity = GasVelocityGridName;
        constexpr Identity scalar = GasDensityTemperatureGridName;
        constexpr Identity pressure = "Pressure"_id;
        constexpr Identity solid = "Solid"_id;
        constexpr Identity velocityWork = "VelocityWork"_id;
        constexpr Identity scalarWork = "ScalarWork"_id;
        constexpr Identity velocityForward = "VelocityForward"_id;
        constexpr Identity scalarForward = "ScalarForward"_id;
        constexpr Identity curl = "Curl"_id;
        constexpr Identity divergence = "Divergence"_id;
        constexpr Identity status = "Status"_id;
        grid.Grids = {
            {velocity, Format::RG16F},
            {scalar, Format::RG16F},
            {GasPreviousVelocityGridName, Format::RG16F},
            {GasPreviousDensityTemperatureGridName, Format::RG16F},
            {pressure, Format::R32F},
            {solid, Format::RGBA16F},
            {velocityWork, Format::RG16F},
            {scalarWork, Format::RG16F},
            {velocityForward, Format::RG16F},
            {scalarForward, Format::RG16F},
            {curl, Format::R16F},
            {divergence, Format::R32F},
            {status, Format::R16F, shift}
        };

        // binding 3 から読み取り、書き込みの順に並ぶ。読み取りはすべて Current。
        grid.Stages.reserve(13);
        const auto addStage = [&](Identity name, std::initializer_list<Identity> reads,
            std::initializer_list<Identity> writes, uint32_t iterations = 1u)
        {
            auto& stage = grid.Stages.emplace_back();
            stage.Name = name;
            stage.ShaderPath = "GasSimulation/" + name.ToString() + ".comp";
            stage.Reads.reserve(reads.size());
            for (Identity read : reads)
            {
                stage.Reads.push_back({read});
            }
            stage.Writes.assign(writes);
            stage.Iterations = iterations;
        };

        const uint32_t iterations = std::clamp(pressureIterations, 1u, GridSimulationMaxStageIterations);
        addStage("GasObstacles"_id, {}, {solid});
        addStage("GasAdvectForward"_id, {velocity, scalar, solid}, {velocityForward, scalarForward});
        addStage("GasAdvectCorrect"_id, {velocity, scalar, velocityForward, scalarForward, solid}, {velocityWork, scalarWork});
        addStage("GasSources"_id, {velocityWork, scalarWork, solid}, {velocityWork, scalarWork});
        addStage("GasCurl"_id, {velocityWork, solid}, {curl});
        addStage("GasForces"_id, {velocityWork, scalarWork, curl, solid}, {velocityWork});
        addStage("GasDivergence"_id, {velocityWork, solid}, {divergence});
        addStage(GasPressureStageName, {pressure, divergence, solid}, {pressure}, iterations);
        addStage("GasProject"_id, {velocityWork, pressure, solid}, {velocityWork});
        addStage("GasCheckFinite"_id, {velocityWork, scalarWork, pressure}, {status});
        addStage("GasSpreadStatus"_id, {status}, {status}, 2u);
        addStage("GasKeepPrevious"_id, {velocity, scalar, status},
            {GasPreviousVelocityGridName, GasPreviousDensityTemperatureGridName});
        addStage("GasPublish"_id, {velocityWork, scalarWork, pressure, status}, {velocity, scalar, pressure});

        // 登録後に圧力の反復を上限まで増やしても、全刻みを実行できる回数を確保する。
        const uint32_t otherDispatches = GetGridSimulationDispatchesPerStep(grid) - iterations;
        grid.MaxDispatchesPerFrame = GridSimulationMaxStepsPerFrame * (otherDispatches + GridSimulationMaxStageIterations);
        return grid;
    }

    GridSimulationFrameInput BuildGasFrameInput(const GasDomainDesc& desc, bool bReset)
    {
        GridSimulationFrameInput frame;
        frame.Domain = GetGasGridDomainName(desc.Name);
        frame.bOverrideSettings = true;
        frame.Settings = GridSettings(desc);
        frame.bReset = bReset;
        frame.Inputs.reserve(desc.Obstacles.size() + desc.Sources.size());

        // 板の中心から測った位置を、格子の最小の角から測った位置に直す。
        const float halfWidth = desc.Width * desc.CellSizeMeters * 0.5f;
        const float halfHeight = desc.Height * desc.CellSizeMeters * 0.5f;
        // 細い物が升目の間を抜けて流れが漏れないよう、半径と半幅を升目の対角線の半分以上に広げる。
        const float minExtent = 0.71f * desc.CellSizeMeters;
        for (const auto& obstacle : desc.Obstacles)
        {
            auto& data = frame.Inputs.emplace_back().Data;
            const bool bBox = obstacle.Shape == GasObstacleShape::Box;
            data[0] = bBox ? GasInputBox : GasInputCircle;
            data[1] = obstacle.PositionMeters[0] + halfWidth;
            data[2] = obstacle.PositionMeters[1] + halfHeight;
            data[3] = bBox ? 0.0f : std::max(obstacle.RadiusMeters, minExtent);
            data[4] = obstacle.VelocityMetersPerSecond[0];
            data[5] = obstacle.VelocityMetersPerSecond[1];
            data[6] = obstacle.AngularVelocityRadiansPerSecond;
            if (bBox)
            {
                data[8] = std::max(obstacle.HalfSizeMeters[0], minExtent);
                data[9] = std::max(obstacle.HalfSizeMeters[1], minExtent);
                data[10] = std::cos(obstacle.RotationRadians);
                data[11] = std::sin(obstacle.RotationRadians);
            }
        }
        for (const auto& source : desc.Sources)
        {
            auto& data = frame.Inputs.emplace_back().Data;
            data[0] = GasInputSource;
            data[1] = source.PositionMeters[0] + halfWidth;
            data[2] = source.PositionMeters[1] + halfHeight;
            data[3] = std::max(source.RadiusMeters, desc.CellSizeMeters);
            data[4] = source.VelocityMetersPerSecond[0];
            data[5] = source.VelocityMetersPerSecond[1];
            data[6] = source.Density;
            data[7] = source.TemperatureDeltaKelvin;
            data[8] = source.VelocityRatePerSecond;
            data[9] = source.DensityRatePerSecond;
            data[10] = source.TemperatureRatePerSecond;
            data[11] = source.EdgeSoftness;
        }
        return frame;
    }

    double CalculateGasDomainDistance(const GasDomainDesc& desc, const double worldPosition[3])
    {
        double delta[3];
        for (size_t i = 0; i < 3; ++i)
        {
            delta[i] = worldPosition[i] - desc.CenterMeters[i];
        }
        // 板への射影を長方形の中に収めると、端や角の外からでも最も近い点が得られる。
        const double halfWidth = 0.5 * desc.Width * desc.CellSizeMeters;
        const double halfHeight = 0.5 * desc.Height * desc.CellSizeMeters;
        const double u = std::clamp(Dot(delta, desc.AxisU), -halfWidth, halfWidth);
        const double v = std::clamp(Dot(delta, desc.AxisV), -halfHeight, halfHeight);
        for (size_t i = 0; i < 3; ++i)
        {
            delta[i] -= u * desc.AxisU[i] + v * desc.AxisV[i];
        }
        return std::hypot(delta[0], delta[1], delta[2]);
    }

    void SelectGasDomains(Container::Span<const GasDomainCandidate> candidates, const GasSimulationLimits& limits,
        uint32_t maxActive, uint32_t availableSlots, Container::VariableArray<uint32_t>& outSelected,
        Container::VariableArray<uint32_t>& outRetained)
    {
        outSelected.clear();
        outRetained.clear();
        if (maxActive == 0 || availableSlots == 0)
        {
            return;
        }

        const double factor = 1.0 - limits.HysteresisRatio;
        const double startDistance = limits.MaxDistanceMeters * factor;
        // ほぼ同じ距離の領域が毎フレーム入れ替わって初期化を繰り返さないよう、登録済みの領域の距離を割り引く。
        const auto nearer = [&](uint32_t a, uint32_t b)
        {
            const auto& first = candidates[a];
            const auto& second = candidates[b];
            const double x = first.bActive ? first.DistanceMeters * factor : first.DistanceMeters;
            const double y = second.bActive ? second.DistanceMeters * factor : second.DistanceMeters;
            if (x != y)
            {
                return x < y;
            }
            return first.bActive != second.bActive ? first.bActive : a < b;
        };

        for (uint32_t i = 0; i < candidates.size(); ++i)
        {
            const auto& candidate = candidates[i];
            const double limit = candidate.bActive ? limits.MaxDistanceMeters : startDistance;
            if (!std::isfinite(candidate.DistanceMeters) || candidate.DistanceMeters > limit)
            {
                continue;
            }
            if (candidate.bEnabled)
            {
                outSelected.push_back(i);
            }
            else if (candidate.bActive)
            {
                outRetained.push_back(i);
            }
        }
        const size_t count = std::min<size_t>(std::min(maxActive, availableSlots), outSelected.size());
        std::partial_sort(outSelected.begin(), outSelected.begin() + count, outSelected.end(), nearer);
        outSelected.resize(count);

        const size_t retained = std::min(availableSlots - count, outRetained.size());
        std::partial_sort(outRetained.begin(), outRetained.begin() + retained, outRetained.end(),
            [&](uint32_t a, uint32_t b)
            {
                const double x = candidates[a].DistanceMeters;
                const double y = candidates[b].DistanceMeters;
                return x != y ? x < y : a < b;
            });
        outRetained.resize(retained);
    }
} // 名前空間 NorvesLib::Core::Rendering

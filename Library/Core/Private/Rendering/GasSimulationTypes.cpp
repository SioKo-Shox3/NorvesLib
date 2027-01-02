#include "Rendering/GasSimulationTypes.h"
#include "Container/UnorderedMap.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <type_traits>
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

        template<typename T>
        double Dot(const double a[3], const T b[3])
        {
            return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        }

        void Cross(const float u[3], const float v[3], double normal[3])
        {
            for (size_t i = 0; i < 3; ++i)
            {
                const size_t j = (i + 1) % 3;
                const size_t k = (i + 2) % 3;
                normal[i] = static_cast<double>(u[j]) * v[k] - static_cast<double>(u[k]) * v[j];
            }
        }

        template<typename TDomain>
        bool PrepareAxes(const TDomain& source, TDomain& target)
        {
            if (!AllFinite(source.AxisU) || !AllFinite(source.AxisV))
            {
                return false;
            }

            // 正規化前に倍精度で外積を取り、平行な軸と長さ 0 の軸を同時に除く。
            const double u[] = {source.AxisU[0], source.AxisU[1], source.AxisU[2]};
            const auto& v = source.AxisV;
            double normal[3];
            Cross(source.AxisU, v, normal);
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

        template<typename TDomain>
        constexpr bool IsVolume = std::is_same_v<TDomain, GasVolumeDesc>;

        template<typename TDomain>
        uint32_t Resolution(uint32_t value)
        {
            constexpr uint32_t minimum = IsVolume<TDomain> ? GasVolumeMinResolution : GasSimulationMinResolution;
            constexpr uint32_t maximum = IsVolume<TDomain> ? GasVolumeMaxResolution : GasSimulationMaxResolution;
            const uint32_t size = std::clamp(value, minimum, maximum);
            return (size + GridSimulationGroupSize - 1u) / GridSimulationGroupSize * GridSimulationGroupSize;
        }

        template<typename TDomain>
        GridSimulationSettings GridSettings(const TDomain& desc)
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
            uint32_t closedSides = (s.bClosedMinU ? 1u : 0u) | (s.bClosedMaxU ? 2u : 0u) |
                (s.bClosedMinV ? 4u : 0u) | (s.bClosedMaxV ? 8u : 0u);
            if constexpr (IsVolume<TDomain>)
            {
                closedSides |= (s.bClosedMinW ? 16u : 0u) | (s.bClosedMaxW ? 32u : 0u);
                double w[3];
                Cross(desc.AxisU, desc.AxisV, w);
                result.Params[12] = static_cast<float>(w[1]);
            }
            result.Params[11] = static_cast<float>(closedSides);
            return result;
        }

        template<typename T>
        T FiniteOr(T value, T fallback)
        {
            return std::isfinite(value) ? value : fallback;
        }

        template<typename TDomain>
        void SanitizeSettings(TDomain& desc)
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

        // シェーダーで距離の二乗や角速度と位置の外積があふれないように設けた上限。どちらも仮の値。
        constexpr float MaxVolumeExtentMeters = 1.0e6f;
        constexpr float MaxVolumeAngularSpeed = 1.0e6f;

        template<size_t N>
        bool SanitizeMotion(const float (&position)[N], float radius, float (&velocity)[N], float maxSpeed)
        {
            if (!AllFinite(position) || !AllFinite(velocity) || !std::isfinite(radius) || radius <= 0.0f)
            {
                return false;
            }
            if constexpr (N == 3)
            {
                if (radius > MaxVolumeExtentMeters || std::any_of(position, position + N,
                    [](float value) { return std::abs(value) > MaxVolumeExtentMeters; }))
                {
                    return false;
                }
            }
            for (float& speed : velocity)
            {
                speed = std::clamp(speed, -maxSpeed, maxSpeed);
            }
            return true;
        }

        template<typename TSource>
        bool SanitizeInput(TSource& source, float maxSpeed)
        {
            if (!SanitizeMotion(source.PositionMeters, source.RadiusMeters, source.VelocityMetersPerSecond, maxSpeed) ||
                !std::isfinite(source.Density) || !std::isfinite(source.TemperatureDeltaKelvin) ||
                !std::isfinite(source.VelocityRatePerSecond) || !std::isfinite(source.DensityRatePerSecond) ||
                !std::isfinite(source.TemperatureRatePerSecond) || !std::isfinite(source.EdgeSoftness))
            {
                return false;
            }

            // 16 ビット浮動小数点の格子で値があふれないように設けた上限は仮の値。
            source.Density = std::clamp(source.Density, 0.0f, 1000.0f);
            source.TemperatureDeltaKelvin = std::clamp(source.TemperatureDeltaKelvin, -5000.0f, 5000.0f);
            source.VelocityRatePerSecond = std::clamp(source.VelocityRatePerSecond, 0.0f, 1000.0f);
            source.DensityRatePerSecond = std::clamp(source.DensityRatePerSecond, 0.0f, 1000.0f);
            source.TemperatureRatePerSecond = std::clamp(source.TemperatureRatePerSecond, 0.0f, 1000.0f);
            source.EdgeSoftness = std::clamp(source.EdgeSoftness, 0.0f, 1.0f);
            return true;
        }

        template<typename TObstacle>
        bool SanitizeObstacle(TObstacle& obstacle, float maxSpeed)
        {
            // 使わない寸法と回転を先に既定値へ戻し、指定した形に必要な値だけを検査する。
            using Shape = decltype(obstacle.Shape);
            const TObstacle defaults;
            if (obstacle.Shape == Shape::Box)
            {
                obstacle.RadiusMeters = defaults.RadiusMeters;
            }
            else
            {
                std::copy_n(defaults.HalfSizeMeters, std::size(defaults.HalfSizeMeters), obstacle.HalfSizeMeters);
            }
            if constexpr (std::is_same_v<TObstacle, GasVolumeObstacle>)
            {
                if (obstacle.Shape != Shape::Capsule)
                {
                    obstacle.HalfHeightMeters = defaults.HalfHeightMeters;
                }
                if (obstacle.Shape == Shape::Sphere)
                {
                    std::copy_n(defaults.Rotation, 4, obstacle.Rotation);
                }
            }

            constexpr float maxSize = std::is_same_v<TObstacle, GasVolumeObstacle> ?
                MaxVolumeExtentMeters : std::numeric_limits<float>::max();
            for (float size : obstacle.HalfSizeMeters)
            {
                if (!std::isfinite(size) || size <= 0.0f || size > maxSize)
                {
                    return false;
                }
            }
            return SanitizeMotion(obstacle.PositionMeters, obstacle.RadiusMeters, obstacle.VelocityMetersPerSecond, maxSpeed);
        }

        bool SanitizeInput(GasObstacle& obstacle, float maxSpeed)
        {
            return (obstacle.Shape == GasObstacleShape::Circle || obstacle.Shape == GasObstacleShape::Box) &&
                std::isfinite(obstacle.RotationRadians) && std::isfinite(obstacle.AngularVelocityRadiansPerSecond) &&
                SanitizeObstacle(obstacle, maxSpeed);
        }

        bool NormalizeRotation(float (&rotation)[4])
        {
            // float の最大値も最小の正の値も、倍精度なら二乗して足せる。
            double squaredLength = 0.0;
            for (double value : rotation)
            {
                squaredLength += value * value;
            }
            if (!std::isfinite(squaredLength) || squaredLength == 0.0)
            {
                return false;
            }
            const double length = std::sqrt(squaredLength);
            // 単位長に丸めた結果は、次に整えるときもそのまま使う。
            if (std::abs(length - 1.0) > 0.5 * std::numeric_limits<float>::epsilon())
            {
                for (float& value : rotation)
                {
                    value = static_cast<float>(value / length);
                }
            }
            return true;
        }

        bool SanitizeInput(GasVolumeObstacle& obstacle, float maxSpeed)
        {
            using Shape = GasVolumeObstacleShape;
            if (obstacle.Shape > Shape::Capsule || !SanitizeObstacle(obstacle, maxSpeed) ||
                !std::isfinite(obstacle.HalfHeightMeters) || obstacle.HalfHeightMeters < 0.0f ||
                obstacle.HalfHeightMeters > MaxVolumeExtentMeters || !NormalizeRotation(obstacle.Rotation) ||
                !AllFinite(obstacle.AngularVelocityRadiansPerSecond))
            {
                return false;
            }
            for (float& speed : obstacle.AngularVelocityRadiansPerSecond)
            {
                speed = std::clamp(speed, -MaxVolumeAngularSpeed, MaxVolumeAngularSpeed);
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

        template<typename TDomain>
        void SanitizeDomains(const Container::VariableArray<TDomain>& inputs, Container::VariableArray<TDomain>& domains,
            GasSimulationSanitizeResult& result)
        {
            // 同名の指定が出そろうまで、源と遮る物はコピーしない。
            Container::UnorderedMap<Identity, size_t, Identity::Hasher> indices;
            Container::VariableArray<const TDomain*> selected;
            indices.reserve(inputs.size());
            selected.reserve(inputs.size());
            domains.reserve(inputs.size());
            for (const auto& source : inputs)
            {
                result.DroppedSources += source.Sources.size();
                result.DroppedObstacles += source.Obstacles.size();
                TDomain domain;
                if (!source.Name.IsValid() || !AllFinite(source.CenterMeters) || !PrepareAxes(source, domain))
                {
                    continue;
                }
                const auto [it, inserted] = indices.try_emplace(source.Name, domains.size());
                domain.Name = source.Name;
                if (inserted)
                {
                    selected.push_back(&source);
                    domains.push_back(std::move(domain));
                }
                else
                {
                    selected[it->second] = &source;
                    domains[it->second] = std::move(domain);
                }
            }

            result.DroppedDomains += inputs.size() - domains.size();
            for (size_t i = 0; i < domains.size(); ++i)
            {
                const auto& source = *selected[i];
                auto& domain = domains[i];
                domain.Width = Resolution<TDomain>(source.Width);
                domain.Height = Resolution<TDomain>(source.Height);
                if constexpr (IsVolume<TDomain>)
                {
                    domain.Depth = Resolution<TDomain>(source.Depth);
                }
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
        }

        template<typename TDomain>
        Identity GridName(const TDomain& desc)
        {
            return IsVolume<TDomain> ? GetGasVolumeGridDomainName(desc.Name) : GetGasGridDomainName(desc.Name);
        }

        template<typename TDomain>
        GridSimulationDomainDesc BuildGrid(const TDomain& desc, uint32_t pressureIterations)
        {
            GridSimulationDomainDesc grid;
            grid.Name = GridName(desc);
            grid.Width = desc.Width;
            grid.Height = desc.Height;
            grid.CellSizeMeters = desc.CellSizeMeters;
            grid.bWorldWindow = false;
            grid.bRequireInputEachUpdate = true;
            grid.MaxInputs = GasSimulationMaxSources + GasSimulationMaxObstacles;
            grid.DefaultSettings = GridSettings(desc);

            uint32_t shortest = std::min(desc.Width, desc.Height);
            if constexpr (IsVolume<TDomain>)
            {
                grid.Depth = desc.Depth;
                shortest = std::min(shortest, desc.Depth);
            }
            uint32_t shift = GridSimulationMaxDownsampleShift;
            while (shift > 0 && (shortest >> shift) < GridSimulationMinResolution)
            {
                --shift;
            }

            using Format = GridSimulationFormat;
            constexpr Format velocityFormat = IsVolume<TDomain> ? Format::RGBA16F : Format::RG16F;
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
                {velocity, velocityFormat},
                {scalar, Format::RG16F},
                {GasPreviousVelocityGridName, velocityFormat},
                {GasPreviousDensityTemperatureGridName, Format::RG16F},
                {pressure, Format::R32F},
                {solid, Format::RGBA16F},
                {velocityWork, velocityFormat},
                {scalarWork, Format::RG16F},
                {velocityForward, velocityFormat},
                {scalarForward, Format::RG16F},
                {curl, IsVolume<TDomain> ? Format::RGBA16F : Format::R32F},
                {divergence, Format::R32F},
                {status, Format::R16F, shift}
            };

            if constexpr (IsVolume<TDomain>)
            {
                for (auto& field : grid.Grids)
                {
                    field.Dimension = GridSimulationDimension::Grid3D;
                }
            }

            // binding 3 から読み取り、書き込みの順に並ぶ。読み取りはすべて Current。
            grid.Stages.reserve(13);
            const auto addStage = [&](Identity name, std::initializer_list<Identity> reads,
                std::initializer_list<Identity> writes, uint32_t iterations = 1u)
            {
                auto& stage = grid.Stages.emplace_back();
                stage.Name = name;
                stage.ShaderPath = "GasSimulation/" + name.ToString() + (IsVolume<TDomain> ? "3D.comp" : ".comp");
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
            addStage("GasSpreadStatus"_id, {status}, {status}, IsVolume<TDomain> ? 3u : 2u);
            addStage("GasKeepPrevious"_id, {velocity, scalar, status},
                {GasPreviousVelocityGridName, GasPreviousDensityTemperatureGridName});
            addStage("GasPublish"_id, {velocityWork, scalarWork, pressure, status}, {velocity, scalar, pressure});

            // 登録後に圧力の反復を上限まで増やしても、全刻みを実行できる回数を確保する。
            const uint32_t otherDispatches = GetGridSimulationDispatchesPerStep(grid) - iterations;
            grid.MaxDispatchesPerFrame = GridSimulationMaxStepsPerFrame * (otherDispatches + GridSimulationMaxStageIterations);
            return grid;
        }

        void PackObstacle(const GasObstacle& obstacle, float minExtent, float data[16])
        {
            const bool bBox = obstacle.Shape == GasObstacleShape::Box;
            data[0] = bBox ? GasInputBox : GasInputCircle;
            data[3] = bBox ? 0.0f : std::max(obstacle.RadiusMeters, minExtent);
            data[6] = obstacle.AngularVelocityRadiansPerSecond;
            if (bBox)
            {
                data[8] = std::max(obstacle.HalfSizeMeters[0], minExtent);
                data[9] = std::max(obstacle.HalfSizeMeters[1], minExtent);
                data[10] = std::cos(obstacle.RotationRadians);
                data[11] = std::sin(obstacle.RotationRadians);
            }
        }

        void PackObstacle(const GasVolumeObstacle& obstacle, float minExtent, float data[16])
        {
            std::copy_n(obstacle.AngularVelocityRadiansPerSecond, 3, data + 8);
            const auto& q = obstacle.Rotation;
            if (obstacle.Shape == GasVolumeObstacleShape::Box)
            {
                data[0] = GasInputBox;
                // w が負なら四元数全体の符号を反転し、p = xyz / (1 + w) を渡す。
                const float sign = q[3] < 0.0f ? -1.0f : 1.0f;
                for (size_t i = 0; i < 3; ++i)
                {
                    data[7 + 4 * i] = std::max(obstacle.HalfSizeMeters[i], minExtent);
                    data[12 + i] = sign * q[i] / (1.0f + std::abs(q[3]));
                }
                return;
            }

            // 球は軸の長さが 0 のカプセルとして渡す。
            data[0] = GasInputCapsule;
            data[7] = std::max(obstacle.RadiusMeters, minExtent);
            if (obstacle.Shape == GasVolumeObstacleShape::Capsule)
            {
                // 局所の +Y 軸を回した方向に、中心から端の半球の中心までの距離を掛ける。
                const double x = q[0], y = q[1], z = q[2], w = q[3];
                const double halfHeight = obstacle.HalfHeightMeters;
                data[12] = static_cast<float>(2.0 * (x * y - w * z) * halfHeight);
                data[13] = static_cast<float>((1.0 - 2.0 * (x * x + z * z)) * halfHeight);
                data[14] = static_cast<float>(2.0 * (y * z + w * x) * halfHeight);
            }
        }

        template<typename TDomain>
        GridSimulationFrameInput BuildFrame(const TDomain& desc, bool bReset)
        {
            GridSimulationFrameInput frame;
            frame.Domain = GridName(desc);
            frame.bOverrideSettings = true;
            frame.Settings = GridSettings(desc);
            frame.bReset = bReset;
            frame.Inputs.reserve(desc.Obstacles.size() + desc.Sources.size());

            // 領域の中心から測った位置を、格子の最小の角から測った位置に直す。
            float halfSize[3] = {desc.Width * desc.CellSizeMeters * 0.5f, desc.Height * desc.CellSizeMeters * 0.5f};
            if constexpr (IsVolume<TDomain>)
            {
                halfSize[2] = desc.Depth * desc.CellSizeMeters * 0.5f;
            }
            const auto addInput = [&](const auto& input) -> GridSimulationInput&
            {
                auto& entry = frame.Inputs.emplace_back();
                for (size_t i = 0; i < std::size(input.PositionMeters); ++i)
                {
                    entry.Data[1 + i] = input.PositionMeters[i] + halfSize[i];
                    entry.Data[4 + i] = input.VelocityMetersPerSecond[i];
                }
                return entry;
            };

            // 細い物の隙間から流れが漏れないよう、半径と半幅を升目の対角線の半分以上に広げる。
            const float minExtent = (IsVolume<TDomain> ? 0.87f : 0.71f) * desc.CellSizeMeters;
            for (const auto& obstacle : desc.Obstacles)
            {
                PackObstacle(obstacle, minExtent, addInput(obstacle).Data);
            }
            for (const auto& source : desc.Sources)
            {
                auto& data = addInput(source).Data;
                data[0] = GasInputSource;
                data[IsVolume<TDomain> ? 7 : 3] = std::max(source.RadiusMeters, desc.CellSizeMeters);
                constexpr size_t start = IsVolume<TDomain> ? 8 : 6;
                data[start] = source.Density;
                data[start + 1] = source.TemperatureDeltaKelvin;
                data[start + 2] = source.VelocityRatePerSecond;
                data[start + 3] = source.DensityRatePerSecond;
                data[start + 4] = source.TemperatureRatePerSecond;
                data[start + 5] = source.EdgeSoftness;
            }
            return frame;
        }

        template<typename TDomain>
        double DomainDistance(const TDomain& desc, const double worldPosition[3])
        {
            double delta[3];
            for (size_t i = 0; i < 3; ++i)
            {
                delta[i] = worldPosition[i] - desc.CenterMeters[i];
            }
            const double halfWidth = 0.5 * desc.Width * desc.CellSizeMeters;
            const double halfHeight = 0.5 * desc.Height * desc.CellSizeMeters;
            const double u = Dot(delta, desc.AxisU);
            const double v = Dot(delta, desc.AxisV);
            if constexpr (IsVolume<TDomain>)
            {
                // 各面からはみ出した分だけを使うので、直方体の内部では必ず 0 になる。
                double w[3];
                Cross(desc.AxisU, desc.AxisV, w);
                const double halfDepth = 0.5 * desc.Depth * desc.CellSizeMeters;
                return std::hypot(std::max(std::abs(u) - halfWidth, 0.0), std::max(std::abs(v) - halfHeight, 0.0),
                    std::max(std::abs(Dot(delta, w)) - halfDepth, 0.0));
            }

            // 板への射影を長方形の中に収めると、端や角の外からでも最も近い点が得られる。
            const double nearestU = std::clamp(u, -halfWidth, halfWidth);
            const double nearestV = std::clamp(v, -halfHeight, halfHeight);
            for (size_t i = 0; i < 3; ++i)
            {
                delta[i] -= nearestU * desc.AxisU[i] + nearestV * desc.AxisV[i];
            }
            return std::hypot(delta[0], delta[1], delta[2]);
        }
    } // 無名名前空間

    GasSimulationSanitizeResult SanitizeGasSimulationScene(const GasSimulationScene& in, GasSimulationScene& out)
    {
        GasSimulationScene scene;
        scene.Limits.MaxActiveDomains = std::min(in.Limits.MaxActiveDomains, GridSimulationMaxDomains);
        scene.Limits.MaxActiveVolumes = std::min(in.Limits.MaxActiveVolumes, GridSimulationMaxDomains);
        scene.Limits.MaxMemoryBytes = in.Limits.MaxMemoryBytes;
        scene.Limits.MaxDistanceMeters = std::max(FiniteOr(in.Limits.MaxDistanceMeters, scene.Limits.MaxDistanceMeters), 0.0);
        scene.Limits.HysteresisRatio = std::clamp(FiniteOr(in.Limits.HysteresisRatio, scene.Limits.HysteresisRatio), 0.0, 0.9);

        GasSimulationSanitizeResult result;
        SanitizeDomains(in.Domains, scene.Domains, result);
        SanitizeDomains(in.Volumes, scene.Volumes, result);
        out = std::move(scene);
        return result;
    }

    Identity GetGasGridDomainName(Identity name)
    {
        return Identity("Gas." + name.ToString());
    }

    Identity GetGasVolumeGridDomainName(Identity name)
    {
        return Identity("GasVolume." + name.ToString());
    }

    GridSimulationDomainDesc BuildGasGridDomain(const GasDomainDesc& desc, uint32_t pressureIterations)
    {
        return BuildGrid(desc, pressureIterations);
    }

    GridSimulationDomainDesc BuildGasGridDomain(const GasVolumeDesc& desc, uint32_t pressureIterations)
    {
        return BuildGrid(desc, pressureIterations);
    }

    GridSimulationFrameInput BuildGasFrameInput(const GasDomainDesc& desc, bool bReset)
    {
        return BuildFrame(desc, bReset);
    }

    GridSimulationFrameInput BuildGasFrameInput(const GasVolumeDesc& desc, bool bReset)
    {
        return BuildFrame(desc, bReset);
    }

    double CalculateGasDomainDistance(const GasDomainDesc& desc, const double worldPosition[3])
    {
        return DomainDistance(desc, worldPosition);
    }

    double CalculateGasDomainDistance(const GasVolumeDesc& desc, const double worldPosition[3])
    {
        return DomainDistance(desc, worldPosition);
    }

    void SelectGasDomains(Container::Span<const GasDomainCandidate> candidates, const GasSimulationLimits& limits,
        const GasDomainBudget& budget, Container::VariableArray<uint32_t>& outSelected,
        Container::VariableArray<uint32_t>& outRetained, Container::VariableArray<uint32_t>& outStoppedByMemory)
    {
        outSelected.clear();
        outRetained.clear();
        outStoppedByMemory.clear();
        if (budget.AvailableSlots == 0 || (budget.MaxActiveDomains == 0 && budget.MaxActiveVolumes == 0))
        {
            return;
        }

        const double factor = 1.0 - limits.HysteresisRatio;
        const double startDistance = limits.MaxDistanceMeters * factor;
        const uint64_t maxDomainBytes = std::min(budget.AvailableMemoryBytes, budget.MaxDomainMemoryBytes);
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
            const double limit = candidate.bActive || candidate.bStoppedByMemory ? limits.MaxDistanceMeters : startDistance;
            const uint32_t maximum = candidate.bVolume ? budget.MaxActiveVolumes : budget.MaxActiveDomains;
            if (maximum == 0 || !std::isfinite(candidate.DistanceMeters) || candidate.DistanceMeters > limit)
            {
                continue;
            }
            // 単独でも入らない領域は、それより遠い領域の選択を妨げない。
            if (candidate.MemoryBytes > maxDomainBytes)
            {
                if (candidate.bActive)
                {
                    outStoppedByMemory.push_back(i);
                }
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
        std::sort(outSelected.begin(), outSelected.end(), nearer);
        std::sort(outRetained.begin(), outRetained.end(),
            [&](uint32_t a, uint32_t b)
            {
                const double x = candidates[a].DistanceMeters;
                const double y = candidates[b].DistanceMeters;
                return x != y ? x < y : a < b;
            });
        uint32_t slots = budget.AvailableSlots;
        uint64_t bytes = budget.AvailableMemoryBytes;
        uint32_t domains = budget.MaxActiveDomains;
        uint32_t volumes = budget.MaxActiveVolumes;
        const auto fit = [&](Container::VariableArray<uint32_t>& indices, bool bRunning)
        {
            uint32_t count = 0;
            uint32_t remainingSlots = slots;
            bool bMemoryFull = false;
            for (uint32_t index : indices)
            {
                const auto& candidate = candidates[index];
                auto& remaining = candidate.bVolume ? volumes : domains;
                if (bRunning && remaining == 0)
                {
                    continue;
                }
                if (remainingSlots == 0)
                {
                    break;
                }

                // 容量で選べなかった領域の数と枠も引き、容量が足りていても選ばれない領域を区別する。
                --remainingSlots;
                if (bRunning)
                {
                    --remaining;
                }
                // 容量が足りなければ、もっと遠い小さな領域も選ばない。
                bMemoryFull = bMemoryFull || candidate.MemoryBytes > bytes;
                if (!bMemoryFull)
                {
                    indices[count++] = index;
                    bytes -= candidate.MemoryBytes;
                }
                else if (candidate.bActive)
                {
                    outStoppedByMemory.push_back(index);
                }
            }
            indices.resize(count);
            slots -= count;
        };
        fit(outSelected, true);
        fit(outRetained, false);
    }
} // 名前空間 NorvesLib::Core::Rendering

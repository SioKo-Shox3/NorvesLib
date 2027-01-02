// チャンクの切り方に依存しない、地形標本化と散布セルの決定的な評価。
#include "ScatterPlacement.h"
#include "TerrainMasks.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Container::AnsiString;
    using Core::Container::VariableArray;
    namespace Asset = Core::Asset;
    namespace TerrainFormat = Asset::CookedTerrainFormatV0;
    using Core::Vegetation::HabitatCondition;
    using Core::Vegetation::HabitatSample;

    const HabitatField HabitatFields[] =
    {
        {"wetness", HabitatCondition::Wetness, TerrainMaskLayerFourCC, 0},
        {"flow", HabitatCondition::Flow, TerrainFormat::EnvironmentLayerFourCC, 0},
        {"sunlight", HabitatCondition::Sunlight, TerrainFormat::EnvironmentLayerFourCC, 1},
        {"windExposure", HabitatCondition::WindExposure, TerrainFormat::EnvironmentLayerFourCC, 2},
        {"soilDepth", HabitatCondition::SoilDepth, TerrainFormat::EnvironmentLayerFourCC, 3},
        {"slopeDegrees", HabitatCondition::Slope, TerrainFormat::HeightLayerFourCC},
        {"heightMeters", HabitatCondition::Height, TerrainFormat::HeightLayerFourCC},
        {"waterDistanceMeters", HabitatCondition::WaterDistance}
    };

    uint32_t AvailableHabitatConditions(const Asset::CookedTerrainData& terrain)
    {
        uint32_t mask = 0;
        for (const auto& field : HabitatFields)
        {
            if (field.Layer == TerrainFormat::HeightLayerFourCC ||
                (field.Layer != 0 && terrain.FindLayer(field.Layer) >= 0))
            {
                mask |= field.Bit();
            }
        }
        return mask;
    }

    void WarnMissingHabitatConditions(uint32_t usedMask, uint32_t availableMask)
    {
        const uint32_t missing = usedMask & ~availableMask;
        if (missing == 0)
        {
            return;
        }
        AnsiString fields;
        for (const auto& field : HabitatFields)
        {
            if ((missing & field.Bit()) == 0)
            {
                continue;
            }
            if (!fields.empty())
            {
                fields += "、";
            }
            fields += field.Name;
            if (field.Layer == 0)
            {
                fields += "（水からの距離を記録する層は未対応）";
            }
            else
            {
                fields += field.Layer == TerrainMaskLayerFourCC ? "（MSK0 なし）" : "（ENV0 なし）";
            }
        }
        std::cerr << "警告: 地形に値がないため、" << fields.c_str() << " の適性を 1 とみなします。\n";
    }

    namespace
    {
        constexpr double Pi = 3.1415926535897932384626433832795;
        // 隣の +/-2 とループの加算に余裕を残す、int64 に変換可能な double の上限。
        constexpr double CellLimit = 9223372036854774784.0;

        bool Fail(AnsiString& error, const char* message)
        {
            // 呼び出し側へ診断だけを返し、外部状態には触れない。
            error = message;
            return false;
        }

        bool IsUnit(double value)
        {
            // NaN も範囲外として扱い、密度や属性への混入を防ぐ。
            return std::isfinite(value) && value >= 0.0 && value <= 1.0;
        }

        double SlopeDegrees(const float (&normal)[3])
        {
            return std::atan2(std::hypot(static_cast<double>(normal[0]), static_cast<double>(normal[2])),
                              static_cast<double>(normal[1])) * (180.0 / Pi);
        }

        uint8_t Byte(double value)
        {
            // 色と枯れ度の量子化は、範囲を確定してから最近整数に丸める。
            return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0, 255.0)));
        }

        struct AcceptedCell
        {
            ScatterCandidate Candidate;
            uint64_t Priority = 0;
        };

        struct PlacementContext
        {
            const ScatterPlacementParams& Params;
            const ScatterSpeciesRule& Rule;
            ScatterTerrainSampler& Terrain;
            uint64_t Species = 0;
            uint64_t SpeciesSeed = 0;
            double CellSize = 0.0;
            double DiskArea = 0.0;
            double SpacingSquared = 0.0;
        };

        void SetTint(const ScatterSpeciesRule& rule, double brightness, ScatterCandidate& candidate)
        {
            const uint8_t tint = Byte(128.0 * (1.0 + rule.BrightnessVariation * (2.0 * brightness - 1.0)));
            candidate.Tint[0] = candidate.Tint[1] = candidate.Tint[2] = tint;
        }

        bool SampleDry(const ScatterSpeciesRule& rule, const ScatterTerrainSampler& terrain, ScatterCandidate& candidate)
        {
            candidate.Dry = 0;
            if (rule.bUseDryGrass)
            {
                float value = 0.0f;
                if (!terrain.SampleLayerChannel(TerrainMaskLayerFourCC, 1, candidate.X, candidate.Z, value))
                {
                    return false;
                }
                candidate.Dry = Byte(static_cast<double>(value) * 255.0);
            }
            return true;
        }

        bool EvaluateCell(const PlacementContext& context, int64_t x, int64_t z,
                          AcceptedCell& out, bool& bSaturated)
        {
            // 近傍も同じ入力で評価する。チャンク番号も走査順も受理と属性に混ぜない。
            const auto random = Core::Scatter::EvaluateScatterCellRandom(context.Params.Seed, context.Species, x, z);
            out.Priority = random.Priority;
            auto& candidate = out.Candidate;
            candidate.CellX = x;
            candidate.CellZ = z;
            candidate.X = Core::Scatter::ScatterCellPosition(context.Params.OriginX, x, random.JitterX, context.CellSize);
            candidate.Z = Core::Scatter::ScatterCellPosition(context.Params.OriginZ, z, random.JitterZ, context.CellSize);
            const auto& rule = context.Rule;
            if (!context.Terrain.SampleSurface(candidate.X, candidate.Z, candidate.Y, candidate.Normal))
            {
                return false;
            }
            // 標高・傾斜・道・湿りでの除外は、適性を掛けた後で密度に 0 を掛けるのと同じ。
            if (rule.bHeightBandEnabled && (candidate.Y < rule.HeightMinM || candidate.Y > rule.HeightMaxM))
            {
                return false;
            }
            if (rule.bSlopeBandEnabled)
            {
                const double slope = SlopeDegrees(candidate.Normal);
                if (slope < rule.SlopeMinDeg || slope > rule.SlopeMaxDeg)
                {
                    return false;
                }
            }
            float value = 0.0f;
            if (rule.bExcludeRoad &&
                (!context.Terrain.SampleLayerChannel(TerrainMaskLayerFourCC, 2, candidate.X, candidate.Z, value) ||
                 value >= rule.RoadThreshold))
            {
                return false;
            }
            if (rule.bWetnessBandEnabled &&
                (!context.Terrain.SampleLayerChannel(TerrainMaskLayerFourCC, 0, candidate.X, candidate.Z, value) ||
                 value < rule.WetnessMin || value > rule.WetnessMax))
            {
                return false;
            }
            double densityFactor = rule.DensitySource.Constant;
            if (rule.DensitySource.bUseLayer)
            {
                if (!context.Terrain.SampleLayerChannel(rule.DensitySource.FourCC, rule.DensitySource.Channel,
                                                       candidate.X, candidate.Z, value))
                {
                    return false;
                }
                densityFactor = value;
            }
            double baseDensity = rule.BaseDensityPerM2;
            if (rule.bHasHabitat)
            {
                const auto sample = context.Terrain.SampleHabitat(candidate.X, candidate.Z, rule.Habitat.RangeMask);
                baseDensity *= Core::Vegetation::EvaluateHabitatAt(rule.Habitat, sample, candidate.X, candidate.Z, context.SpeciesSeed);
            }
            const double density = baseDensity * densityFactor;
            if (density <= 0.0)
            {
                return false;
            }
            // Matérn II の逆変換で局所最大の損失を補う。格子ジッタでは近似であり、低占有率ほど合う。
            // rho*pi*r^2 >= 1 は有限の逆変換を持たないため、受理確率の上限 1 へ直接張り付ける。
            const double occupancy = density * context.DiskArea;
            double probability = 1.0;
            if (occupancy >= 1.0)
            {
                bSaturated = true;
            }
            else
            {
                const double lambda = -std::log1p(-occupancy) / context.DiskArea;
                probability = std::min(1.0, lambda * context.CellSize * context.CellSize);
            }
            if (random.Acceptance >= probability)
            {
                return false;
            }
            candidate.Yaw = random.Yaw * (2.0 * Pi);
            // 上端直前の u による演算の丸めでも、半開区間のヨーを保つ。
            candidate.Yaw = std::min(candidate.Yaw, std::nextafter(2.0 * Pi, 0.0));
            candidate.Scale = std::exp(std::lerp(std::log(rule.ScaleMin), std::log(rule.ScaleMax), random.Scale));
            candidate.Rank = static_cast<uint8_t>(random.Rank >> 56);
            candidate.SortKey = (static_cast<uint64_t>(candidate.Rank) << 56) | (random.Rank & 0x00ffffffffffffffull);
            SetTint(rule, random.Brightness, candidate);
            return SampleDry(rule, context.Terrain, candidate);
        }

        bool IsHigher(const AcceptedCell& other, const AcceptedCell& current)
        {
            // 優先度の衝突にもセル座標の辞書順を使い、常にただ一つの全順序を定める。
            if (other.Priority != current.Priority)
            {
                return other.Priority > current.Priority;
            }
            if (other.Candidate.CellX != current.Candidate.CellX)
            {
                return other.Candidate.CellX > current.Candidate.CellX;
            }
            return other.Candidate.CellZ > current.Candidate.CellZ;
        }

        bool IsDominated(const PlacementContext& context, const AcceptedCell& current, bool& bSaturated)
        {
            const auto& candidate = current.Candidate;
            // 5×5 の外では少なくとも一軸で 2 セル分以上離れるため、最小間隔を下回らない。
            for (int64_t dz = -2; dz <= 2; ++dz)
            {
                for (int64_t dx = -2; dx <= 2; ++dx)
                {
                    if (dx == 0 && dz == 0)
                    {
                        continue;
                    }
                    AcceptedCell other;
                    if (!EvaluateCell(context, candidate.CellX + dx, candidate.CellZ + dz, other, bSaturated) ||
                        !IsHigher(other, current))
                    {
                        continue;
                    }
                    const double deltaX = other.Candidate.X - candidate.X;
                    const double deltaZ = other.Candidate.Z - candidate.Z;
                    if (deltaX * deltaX + deltaZ * deltaZ < context.SpacingSquared)
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        bool Validate(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                      ScatterTerrainSampler& terrain, double spacing, AnsiString& error)
        {
            // 不正値と必須層の欠落を走査の前に拒否し、部分的な成功を返さない。
            if (!terrain.IsInitialized())
            {
                return Fail(error, "散布の地形標本器が初期化されていません");
            }
            if (!std::isfinite(params.ChunkSizeM) || params.ChunkSizeM <= 0.0 ||
                !std::isfinite(params.OriginX) || !std::isfinite(params.OriginZ) ||
                params.OriginX != terrain.GetMinX() || params.OriginZ != terrain.GetMinZ())
            {
                return Fail(error, "散布のチャンク寸法は有限な正値、格子原点は地形の原点である必要があります");
            }
            if (rule.Name.empty() || (rule.RenderPath != Asset::ScatterRenderPath::Mega && rule.RenderPath != Asset::ScatterRenderPath::Foliage) ||
                !std::isfinite(rule.MeshRadiusM) || rule.MeshRadiusM < 0.0 ||
                !std::isfinite(rule.MinSpacingM) || rule.MinSpacingM < 0.0 ||
                !std::isfinite(spacing) || spacing <= 0.0 ||
                !std::isfinite(rule.ScaleMin) || !std::isfinite(rule.ScaleMax) || rule.ScaleMin <= 0.0 || rule.ScaleMax < rule.ScaleMin ||
                !std::isfinite(rule.BaseDensityPerM2) || rule.BaseDensityPerM2 < 0.0 ||
                !IsUnit(rule.SlopeFollow) || !IsUnit(rule.BrightnessVariation) || !std::isfinite(rule.WindStiffness) || rule.WindStiffness < 0.0)
            {
                return Fail(error, "散布の種名・描画経路・半径・間隔・拡大・密度・属性の範囲が不正です");
            }
            if ((rule.bHeightBandEnabled && (!std::isfinite(rule.HeightMinM) || !std::isfinite(rule.HeightMaxM) || rule.HeightMinM > rule.HeightMaxM)) ||
                (rule.bSlopeBandEnabled && (!std::isfinite(rule.SlopeMinDeg) || !std::isfinite(rule.SlopeMaxDeg) ||
                                           rule.SlopeMinDeg < 0.0 || rule.SlopeMaxDeg > 90.0 || rule.SlopeMinDeg > rule.SlopeMaxDeg)) ||
                (rule.bExcludeRoad && !IsUnit(rule.RoadThreshold)) ||
                (rule.bWetnessBandEnabled && (!IsUnit(rule.WetnessMin) || !IsUnit(rule.WetnessMax) || rule.WetnessMin > rule.WetnessMax)))
            {
                return Fail(error, "散布の標高・傾斜・道・湿りの条件が不正です");
            }
            if (rule.bHasHabitat)
            {
                const auto& habitat = rule.Habitat;
                for (const auto& field : HabitatFields)
                {
                    if ((habitat.RangeMask & field.Bit()) != 0 &&
                        !Core::Vegetation::IsValidHabitatRange(habitat.Ranges[static_cast<uint32_t>(field.Condition)]))
                    {
                        error = "種 " + rule.Name + " の habitat." + field.Name + " は有限の 4 個の数を昇順に並べてください";
                        return false;
                    }
                }
                if (!IsUnit(habitat.NoiseAmplitude))
                {
                    error = "種 " + rule.Name + " の habitat.noiseAmplitude は 0 以上 1 以下の数で指定してください";
                    return false;
                }
                if (!std::isfinite(habitat.NoiseScaleMeters) || habitat.NoiseScaleMeters <= 0.0f)
                {
                    error = "種 " + rule.Name + " の habitat.noiseScaleMeters は有限の正の数で指定してください";
                    return false;
                }
                if (!terrain.LoadHabitatLayers(habitat.RangeMask, error))
                {
                    return false;
                }
            }
            if (rule.DensitySource.bUseLayer)
            {
                if (!terrain.LoadLayerIfPresent(rule.DensitySource.FourCC, error))
                {
                    return false;
                }
                if (!terrain.HasLayerChannel(rule.DensitySource.FourCC, rule.DensitySource.Channel))
                {
                    return Fail(error, "散布の密度に指定した地形の層またはチャンネルがありません");
                }
            }
            else if (!IsUnit(rule.DensitySource.Constant))
            {
                return Fail(error, "散布の定数の密度倍率は 0 から 1 の有限値である必要があります");
            }
            if ((rule.bExcludeRoad || rule.bWetnessBandEnabled || rule.bUseDryGrass) &&
                !terrain.LoadLayerIfPresent(TerrainMaskLayerFourCC, error))
            {
                return false;
            }
            if ((rule.bExcludeRoad && !terrain.HasLayerChannel(TerrainMaskLayerFourCC, 2)) ||
                (rule.bWetnessBandEnabled && !terrain.HasLayerChannel(TerrainMaskLayerFourCC, 0)) ||
                (rule.bUseDryGrass && !terrain.HasLayerChannel(TerrainMaskLayerFourCC, 1)))
            {
                return Fail(error, "散布の除外または枯れ度の参照に必要な MSK0 のチャンネルがありません");
            }
            return true;
        }

        bool PreparePlacement(PlacementContext& context, AnsiString& error)
        {
            const double spacing = ResolveScatterMinSpacing(context.Rule);
            if (!Validate(context.Params, context.Rule, context.Terrain, spacing, error))
            {
                return false;
            }
            context.CellSize = Core::Scatter::ResolveScatterCellSize(spacing);
            context.DiskArea = Pi * spacing * spacing;
            if (!std::isfinite(context.DiskArea) || context.DiskArea <= 0.0 || context.CellSize * context.CellSize <= 0.0)
            {
                return Fail(error, "散布の最小間隔の面積が数値の範囲外です");
            }
            context.Species = ScatterSpeciesKey(context.Rule.Name);
            // セル座標を混ぜる直前の値を、種ごとの雑音にも使う。セルの乱数は消費しない。
            context.SpeciesSeed = MixScatterSeed(MixScatterSeed(context.Params.Seed + 0x9e3779b97f4a7c15ull) ^ context.Species);
            context.SpacingSquared = spacing * spacing;
            return true;
        }

        double ChunkBoundary(double origin, double chunkSize, double index)
        {
            return origin + index * chunkSize;
        }

        struct PlacementAxis
        {
            double Origin;
            float ChunkSize;
            uint32_t GridCount;
            double SpecChunkSize;
            double TerrainEnd;
            double CellSize;
            double ScanEnd;
            int64_t LastCell = -1;

            PlacementAxis(double origin, double terrainEnd, double chunkSize, double cellSize, uint32_t gridCount)
                : Origin(origin), ChunkSize(static_cast<float>(chunkSize)), GridCount(gridCount),
                  SpecChunkSize(chunkSize), TerrainEnd(terrainEnd), CellSize(cellSize),
                  ScanEnd(std::min(ChunkBoundary(origin, chunkSize, gridCount), terrainEnd))
            {
                const double last = CellIndex(ScanEnd);
                if (last >= 0 && last <= CellLimit)
                {
                    LastCell = static_cast<int64_t>(last);
                }
            }

            double CellIndex(double position) const
            {
                return std::floor((position - Origin) / CellSize);
            }

            double Boundary(double index) const
            {
                return ChunkBoundary(Origin, ChunkSize, index);
            }
        };

        bool ResolveCellRange(const PlacementAxis& axis, int32_t chunk, const PlacementContext& context,
                              int64_t& first, int64_t& last, AnsiString& error)
        {
            const double lower = axis.Boundary(chunk);
            const double next = axis.Boundary(chunk + 1.0);
            const double specLower = ChunkBoundary(axis.Origin, axis.SpecChunkSize, chunk);
            const double specNext = ChunkBoundary(axis.Origin, axis.SpecChunkSize, chunk + 1.0);
            if (chunk < 0 || static_cast<uint32_t>(chunk) >= axis.GridCount || !std::isfinite(axis.ScanEnd) ||
                !std::isfinite(lower) || !std::isfinite(next) ||
                !std::isfinite(specLower) || !std::isfinite(specNext) || specNext <= specLower)
            {
                return Fail(error, "散布のチャンクの世界座標の範囲が不正です");
            }
            const bool bLastChunk = static_cast<uint32_t>(chunk) + 1 == axis.GridCount;
            // 幅を float に丸めて境目が重なっても、最後のチャンクには走査末端までの候補が残り得る。
            // 地形の端に丸まった候補も調べるため、始点が端と一致するチャンクは残す。
            if (lower > axis.ScanEnd || context.Rule.BaseDensityPerM2 == 0.0 || (!bLastChunk && next <= lower))
            {
                first = 0;
                last = -1;
                return true;
            }
            if (axis.LastCell < 0)
            {
                return Fail(error, "散布のセル座標が int64 の範囲外です");
            }
            const double cellSize = context.CellSize;
            const double upper = bLastChunk ? axis.ScanEnd : std::min(next, axis.ScanEnd);
            first = static_cast<int64_t>(axis.CellIndex(lower));
            last = static_cast<int64_t>(axis.CellIndex(upper));
            // 位置の計算で境目に届くセルだけを追加し、外周のセル範囲は広げない。
            constexpr double MaxJitter = 1.0 - 0x1.0p-53;
            while (first > 0 && Core::Scatter::ScatterCellPosition(axis.Origin, first - 1, MaxJitter, cellSize) >= lower)
            {
                --first;
            }
            while (last < axis.LastCell && Core::Scatter::ScatterCellPosition(axis.Origin, last + 1, 0.0, cellSize) < upper)
            {
                ++last;
            }
            return true;
        }

        int32_t FindChunkIndex(double position, double origin, double chunkSize, int64_t last)
        {
            // 境界で割り算が丸まるのを避け、位置以下の最後の始点を探す。
            int64_t first = 0;
            while (last - first > 1)
            {
                const int64_t middle = first + (last - first) / 2;
                if (position < ChunkBoundary(origin, chunkSize, static_cast<double>(middle)))
                {
                    last = middle;
                }
                else
                {
                    first = middle;
                }
            }
            return static_cast<int32_t>(first);
        }

        int32_t FindOwningChunkAxis(double position, int64_t cell, const PlacementAxis& axis)
        {
            if (axis.GridCount == 0)
            {
                return -1;
            }
            // 位置が境目に丸まると、元のセルがその区間の走査範囲から外れることがある。
            const int32_t chunk = FindChunkIndex(position, axis.Origin, axis.SpecChunkSize, axis.GridCount);
            const double lower = ChunkBoundary(axis.Origin, axis.SpecChunkSize, chunk);
            const double upper = ChunkBoundary(axis.Origin, axis.SpecChunkSize, chunk + 1.0);
            if (!std::isfinite(lower) || !std::isfinite(upper) || lower >= axis.TerrainEnd ||
                position < lower || position >= upper)
            {
                return -1;
            }
            const double first = axis.CellIndex(lower);
            const double last = axis.CellIndex(std::min(upper, axis.TerrainEnd));
            if (!std::isfinite(first) || !std::isfinite(last) || first < -CellLimit || last > CellLimit ||
                cell < static_cast<int64_t>(first) || cell > static_cast<int64_t>(last))
            {
                return -1;
            }
            return FindChunkIndex(position, axis.Origin, axis.ChunkSize, axis.GridCount);
        }

        void FitScatterChunkAxis(double& position, double lower, float chunkSize)
        {
            // 書き出しの上端は次の始点と丸めが異なることがある。
            position = std::clamp(position, lower, lower + chunkSize);
        }
    } // namespace

    bool ScatterTerrainSampler::Initialize(const Asset::CookedTerrainData& terrain, AnsiString& error)
    {
        // 地形を値として保持するので、初期化元の構造体を破棄しても結果と寿命は変わらない。
        m_bInitialized = false;
        m_Layers.clear();
        m_Terrain = {};
        error.clear();
        if (terrain.CellCountX == 0 || terrain.CellCountZ == 0 || terrain.TileCells == 0 || terrain.TileCells == UINT32_MAX ||
            terrain.CellCountX % terrain.TileCells != 0 || terrain.CellCountZ % terrain.TileCells != 0 ||
            terrain.TileCountX != terrain.CellCountX / terrain.TileCells || terrain.TileCountZ != terrain.CellCountZ / terrain.TileCells ||
            static_cast<uint64_t>(terrain.TileCountX) * terrain.TileCountZ != terrain.Tiles.size() ||
            terrain.TileIndexByCoord.size() != terrain.Tiles.size() ||
            !std::isfinite(terrain.CellSizeM) || terrain.CellSizeM <= 0.0f ||
            !std::isfinite(terrain.OriginX) || !std::isfinite(terrain.OriginY) || !std::isfinite(terrain.OriginZ) ||
            !std::isfinite(terrain.HeightMinM) || !std::isfinite(terrain.HeightMaxM) || terrain.HeightMinM > terrain.HeightMaxM ||
            !std::isfinite(static_cast<float>(terrain.OriginY + terrain.HeightMinM)) ||
            !std::isfinite(static_cast<float>(terrain.OriginY + terrain.HeightMaxM)))
        {
            return Fail(error, "散布に使う地形の格子・タイル・原点・高さの写像が不正です");
        }
        m_Terrain = terrain;
        if (!std::isfinite(GetMaxX()) || !std::isfinite(GetMaxZ()) || GetMaxX() <= GetMinX() || GetMaxZ() <= GetMinZ())
        {
            return Fail(error, "散布に使う地形の世界座標の範囲が不正です");
        }
        const int32_t heightLayer = terrain.FindLayer(Asset::CookedTerrainFormatV0::HeightLayerFourCC);
        if (heightLayer < 0)
        {
            return Fail(error, "散布に使う地形に HGT0 がありません");
        }
        const size_t side = terrain.GetSamplesPerSide();
        if (side > std::numeric_limits<size_t>::max() / side / 4)
        {
            return Fail(error, "散布に使う地形のタイル標本数が大きすぎます");
        }
        for (uint32_t tz = 0; tz < terrain.TileCountZ; ++tz)
        {
            for (uint32_t tx = 0; tx < terrain.TileCountX; ++tx)
            {
                uint32_t tileIndex = 0;
                if (!terrain.FindTile(tx, tz, &tileIndex) ||
                    terrain.GetLayerBlob(tileIndex, static_cast<uint32_t>(heightLayer)).GetSize() != side * side * 2)
                {
                    return Fail(error, "散布に使う地形のタイルまたは HGT0 の標本が欠けています");
                }
            }
        }
        m_bInitialized = true;
        return true;
    }

    bool ScatterTerrainSampler::LoadLayerIfPresent(Asset::AssetPackageFourCC fourCC, AnsiString& error)
    {
        if (!m_bInitialized)
        {
            return Fail(error, "散布の地形標本器が初期化されていません");
        }
        for (const auto& layer : m_Layers)
        {
            if (layer.FourCC == fourCC)
            {
                return true;
            }
        }
        const int32_t index = m_Terrain.FindLayer(fourCC);
        if (index < 0)
        {
            // 層の欠落はチャンネルの欠落と合わせて、使い道ごとに Validate で報告する。
            return true;
        }
        const uint32_t layerIndex = static_cast<uint32_t>(index);
        const auto& source = m_Terrain.Layers[layerIndex];
        const size_t side = m_Terrain.GetSamplesPerSide();
        Layer layer;
        layer.FourCC = source.FourCC;
        switch (source.PixelFormat)
        {
        case Asset::CookedTexturePixelFormat::R8UNorm:
            layer.Channels = 1;
            break;
        case Asset::CookedTexturePixelFormat::RG8UNorm:
            layer.Channels = 2;
            break;
        case Asset::CookedTexturePixelFormat::RGBA8UNorm:
            layer.Channels = 4;
            break;
        default:
            return Fail(error, "散布の地形の層は非圧縮の R8・RG8・RGBA8 である必要があります");
        }
        layer.Textures.reserve(m_Terrain.Tiles.size());
        for (uint32_t tileIndex = 0; tileIndex < m_Terrain.Tiles.size(); ++tileIndex)
        {
            auto parsed = Asset::ParseCookedTexture(m_Terrain.GetLayerBlob(tileIndex, layerIndex));
            if (!parsed.Succeeded() || parsed.Texture.PixelFormat != source.PixelFormat ||
                parsed.Texture.ColorSpace != Asset::CookedTextureColorSpace::Linear || parsed.Texture.LayerCount != 1 ||
                parsed.Texture.Width != side || parsed.Texture.Height != side ||
                parsed.Texture.GetMipBytes(0).size() != side * side * layer.Channels)
            {
                return Fail(error, "散布に使う地形の層をセル角格子の linear NVTEX として解析できません");
            }
            layer.Textures.push_back(std::move(parsed.Texture));
        }
        m_Layers.push_back(std::move(layer));
        return true;
    }

    bool ScatterTerrainSampler::LoadHabitatLayers(uint32_t mask, AnsiString& error)
    {
        if (!m_bInitialized)
        {
            return Fail(error, "生育条件を調べる地形が初期化されていません");
        }
        for (const auto& field : HabitatFields)
        {
            if ((mask & field.Bit()) == 0 || field.Layer == 0 || field.Layer == TerrainFormat::HeightLayerFourCC)
            {
                continue;
            }
            if (!LoadLayerIfPresent(field.Layer, error))
            {
                return false;
            }
            if (m_Terrain.FindLayer(field.Layer) >= 0 && !HasLayerChannel(field.Layer, field.Channel))
            {
                error = AnsiString("地形の層に habitat.") + field.Name + " に必要なチャンネルがありません";
                return false;
            }
        }
        return true;
    }

    HabitatSample ScatterTerrainSampler::SampleHabitat(double x, double z, uint32_t mask) const
    {
        HabitatSample sample;
        double height = 0.0;
        float normal[3];
        bool bHasSurface = false;
        for (const auto& field : HabitatFields)
        {
            if ((mask & field.Bit()) == 0 || field.Layer == 0)
            {
                continue;
            }
            float value = 0.0f;
            if (field.Layer == TerrainFormat::HeightLayerFourCC)
            {
                if (!bHasSurface && !SampleSurface(x, z, height, normal))
                {
                    return {};
                }
                bHasSurface = true;
                value = static_cast<float>(field.Condition == HabitatCondition::Slope ? SlopeDegrees(normal) : height);
            }
            else if (!SampleLayerChannel(field.Layer, field.Channel, x, z, value))
            {
                continue;
            }
            sample.Set(field.Condition, value);
        }
        return sample;
    }

    bool ScatterTerrainSampler::Locate(double x, double z, uint32_t& tileIndex,
                                       uint32_t& column, uint32_t& row, double& fu, double& fv) const
    {
        // 境界は正側のセル、外周だけ最後のセルを選び、高さと層のタイル選択を一致させる。
        if (!m_bInitialized || !std::isfinite(x) || !std::isfinite(z) ||
            x < GetMinX() || x > GetMaxX() || z < GetMinZ() || z > GetMaxZ())
        {
            return false;
        }
        const double gx = std::clamp((x - GetMinX()) / m_Terrain.CellSizeM, 0.0, static_cast<double>(m_Terrain.CellCountX));
        const double gz = std::clamp((z - GetMinZ()) / m_Terrain.CellSizeM, 0.0, static_cast<double>(m_Terrain.CellCountZ));
        column = static_cast<uint32_t>(std::min(std::floor(gx), static_cast<double>(m_Terrain.CellCountX - 1)));
        row = static_cast<uint32_t>(std::min(std::floor(gz), static_cast<double>(m_Terrain.CellCountZ - 1)));
        fu = gx - column;
        fv = gz - row;
        return m_Terrain.FindTile(column / m_Terrain.TileCells, row / m_Terrain.TileCells, &tileIndex) != nullptr;
    }

    bool ScatterTerrainSampler::SampleSurface(double x, double z, double& y, float (&normal)[3]) const
    {
        // LOD0 の対角線はタイル内番号ではなく全体のセル番号の偶奇で決める。
        uint32_t tileIndex = 0, column = 0, row = 0;
        double fu = 0.0, fv = 0.0;
        if (!Locate(x, z, tileIndex, column, row, fu, fv))
        {
            return false;
        }
        const uint32_t sx = column % m_Terrain.TileCells, sz = row % m_Terrain.TileCells;
        const auto at = [&](uint32_t dx, uint32_t dz)
        {
            // メッシュの頂点と同じく OriginY を加えた後 float に丸める。
            return static_cast<double>(static_cast<float>(m_Terrain.OriginY +
                m_Terrain.DecodeHeightM(m_Terrain.GetHeightSample(tileIndex, sx + dx, sz + dz))));
        };
        const double h00 = at(0, 0), h10 = at(1, 0), h01 = at(0, 1), h11 = at(1, 1);
        double base = h00, dx = 0.0, dz = 0.0;
        if (((column + row) & 1u) == 0)
        {
            if (fu >= fv)
            {
                dx = h10 - h00;
                dz = h11 - h10;
            }
            else
            {
                dx = h11 - h01;
                dz = h01 - h00;
            }
        }
        else if (fu + fv <= 1.0)
        {
            dx = h10 - h00;
            dz = h01 - h00;
        }
        else
        {
            base = h10 + h01 - h11;
            dx = h11 - h01;
            dz = h11 - h10;
        }
        y = base + dx * fu + dz * fv;
        const double nx = -dx / m_Terrain.CellSizeM, nz = -dz / m_Terrain.CellSizeM;
        const double length = std::hypot(nx, 1.0, nz);
        if (!std::isfinite(y) || !std::isfinite(length))
        {
            return false;
        }
        normal[0] = static_cast<float>(nx / length);
        normal[1] = static_cast<float>(1.0 / length);
        normal[2] = static_cast<float>(nz / length);
        return true;
    }

    bool ScatterTerrainSampler::SampleHeight(double x, double z, double& y) const
    {
        // 高さと法線を共通の面選択から求め、対角線上でも規則がずれないようにする。
        float normal[3];
        return SampleSurface(x, z, y, normal);
    }

    bool ScatterTerrainSampler::SampleNormal(double x, double z, float (&normal)[3]) const
    {
        // 同じ面の勾配から上向きの法線を求め、周囲の標本や走査順には依存しない。
        double y = 0.0;
        return SampleSurface(x, z, y, normal);
    }

    bool ScatterTerrainSampler::SampleLayerChannel(Asset::AssetPackageFourCC fourCC, uint8_t channel,
                                                   double x, double z, float& value) const
    {
        // 展開済みの層のセル角だけを読み、共有辺を含めて双一次で連続に補間する。
        uint32_t tileIndex = 0, column = 0, row = 0;
        double fu = 0.0, fv = 0.0;
        if (!Locate(x, z, tileIndex, column, row, fu, fv))
        {
            return false;
        }
        for (const auto& layer : m_Layers)
        {
            if (layer.FourCC != fourCC || channel >= layer.Channels)
            {
                continue;
            }
            const auto pixels = layer.Textures[tileIndex].GetMipBytes(0);
            const size_t side = m_Terrain.GetSamplesPerSide();
            const size_t sx = column % m_Terrain.TileCells, sz = row % m_Terrain.TileCells;
            const auto at = [&](size_t dx, size_t dz)
            {
                // 正規化は補間の後に行い、途中で 8bit へ丸めない。
                return static_cast<double>(pixels[((sz + dz) * side + sx + dx) * layer.Channels + channel]);
            };
            const double top = std::lerp(at(0, 0), at(1, 0), fu);
            const double bottom = std::lerp(at(0, 1), at(1, 1), fu);
            value = static_cast<float>(std::clamp(std::lerp(top, bottom, fv) / 255.0, 0.0, 1.0));
            return true;
        }
        return false;
    }

    bool ScatterTerrainSampler::HasLayerChannel(Asset::AssetPackageFourCC fourCC, uint8_t channel) const
    {
        // 全タイルで検査済みのチャンネル数だけを問い合わせる。
        if (!m_bInitialized)
        {
            return false;
        }
        for (const auto& layer : m_Layers)
        {
            if (layer.FourCC == fourCC && channel < layer.Channels)
            {
                return true;
            }
        }
        return false;
    }

    bool ScatterTerrainSampler::IsInitialized() const
    {
        // 初期化が途中で失敗した場合も使用可能と見なさない。
        return m_bInitialized;
    }

    double ScatterTerrainSampler::GetMinX() const
    {
        // 地形原点は散布格子とチャンクの共通の基準である。
        return m_Terrain.OriginX;
    }

    double ScatterTerrainSampler::GetMaxX() const
    {
        // 外周の頂点までを標本化可能な範囲に含める。
        return m_Terrain.OriginX + static_cast<double>(m_Terrain.CellCountX) * m_Terrain.CellSizeM;
    }

    double ScatterTerrainSampler::GetMinZ() const
    {
        // Z も X と同じ原点規則を使う。
        return m_Terrain.OriginZ;
    }

    double ScatterTerrainSampler::GetMaxZ() const
    {
        // タイルの数でなく全体のセル数から外周を求める。
        return m_Terrain.OriginZ + static_cast<double>(m_Terrain.CellCountZ) * m_Terrain.CellSizeM;
    }

    double ResolveScatterMinSpacing(const ScatterSpeciesRule& rule)
    {
        return Core::Scatter::ResolveScatterMinSpacing(rule.MinSpacingM, rule.MeshRadiusM, rule.ScaleMax);
    }

    bool IsScatterCandidateBefore(const ScatterCandidate& a, const ScatterCandidate& b)
    {
        if (a.Rank != b.Rank)
        {
            return a.Rank < b.Rank;
        }
        if (a.SortKey != b.SortKey)
        {
            return a.SortKey < b.SortKey;
        }
        if (a.CellX != b.CellX)
        {
            return a.CellX < b.CellX;
        }
        return a.CellZ < b.CellZ;
    }

    int32_t FitScatterChunkAxis(double& position, double origin, float chunkSize, uint32_t gridCount)
    {
        const int32_t index = FindChunkIndex(position, origin, chunkSize, gridCount);
        FitScatterChunkAxis(position, ChunkBoundary(origin, chunkSize, index), chunkSize);
        return index;
    }

    uint32_t FitScatterListAxis(double& position, double origin, double chunkSize, uint32_t gridCount, uint32_t index)
    {
        // 割り算の丸めで格子外の判定を通った座標を寄せると、範囲外の入力が端の個体として焼けてしまう。
        // 元の座標のまま返し、受け付けるかどうかは書き出しの範囲の検査に任せる。
        if (position < origin || position >= ChunkBoundary(origin, chunkSize, gridCount))
        {
            return index;
        }
        const float width = static_cast<float>(chunkSize);
        if (static_cast<double>(width) == chunkSize)
        {
            // 割り算で求めたチャンクの上端にも、そのまま書き出せる位置がある。
            double fitted = position;
            FitScatterChunkAxis(fitted, ChunkBoundary(origin, width, index), width);
            if (fitted == position)
            {
                return index;
            }
        }
        return static_cast<uint32_t>(FitScatterChunkAxis(position, origin, width, gridCount));
    }

    bool ApplyScatterEdit(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                          ScatterTerrainSampler& terrain, const Core::Scatter::ScatterEditRecord& edit,
                          ScatterCandidate& candidate, AnsiString& error)
    {
        if (edit.bHasPosition)
        {
            // 追加だけの種でも、枯れ度を読む前に必要な層を展開する。
            if (!Validate(params, rule, terrain, ResolveScatterMinSpacing(rule), error))
            {
                return false;
            }
            candidate.X = edit.PositionX;
            candidate.Z = edit.PositionZ;
            if (!terrain.SampleHeight(candidate.X, candidate.Z, candidate.Y) ||
                !terrain.SampleNormal(candidate.X, candidate.Z, candidate.Normal) ||
                !SampleDry(rule, terrain, candidate))
            {
                return Fail(error, "散布の修正位置で地形を読み取れません");
            }
        }
        if (edit.bHasHeightOffset)
        {
            candidate.Y += edit.HeightOffsetMeters;
        }
        if (edit.bHasYaw)
        {
            double degrees = std::fmod(edit.YawDegrees, 360.0);
            if (degrees < 0.0)
            {
                degrees += 360.0;
            }
            candidate.Yaw = std::min(degrees * (Pi / 180.0), std::nextafter(2.0 * Pi, 0.0));
        }
        if (edit.bHasScale)
        {
            candidate.Scale = edit.Scale;
        }
        if (edit.Operation == Core::Scatter::ScatterEditOperation::Add)
        {
            const uint64_t key = MixScatterSeed(MixScatterSeed(ScatterSpeciesKey(rule.Name)) ^ ScatterSpeciesKey(edit.Name));
            candidate.SortKey = key;
            candidate.Rank = static_cast<uint8_t>(key >> 56);
            const uint64_t brightness = MixScatterSeed(key + 0x9e3779b97f4a7c15ull);
            SetTint(rule, static_cast<double>(brightness >> 11) * 0x1.0p-53, candidate);
        }
        return true;
    }

    bool PlaceScatterCell(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                          ScatterTerrainSampler& terrain, int64_t cellX, int64_t cellZ,
                          uint32_t gridCountX, uint32_t gridCountZ, ScatterCandidate& out,
                          int32_t& chunkX, int32_t& chunkZ, bool& bPlaced, AnsiString& error)
    {
        bPlaced = false;
        error.clear();
        PlacementContext context{params, rule, terrain};
        if (!PreparePlacement(context, error))
        {
            return false;
        }
        if (rule.BaseDensityPerM2 == 0.0 || cellX < INT64_MIN + 2 || cellX > INT64_MAX - 2 ||
            cellZ < INT64_MIN + 2 || cellZ > INT64_MAX - 2)
        {
            return true;
        }
        AcceptedCell current;
        bool bSaturated = false;
        const auto& candidate = current.Candidate;
        if (!EvaluateCell(context, cellX, cellZ, current, bSaturated))
        {
            return true;
        }
        const PlacementAxis axisX(params.OriginX, terrain.GetMaxX(), params.ChunkSizeM, context.CellSize, gridCountX);
        const PlacementAxis axisZ(params.OriginZ, terrain.GetMaxZ(), params.ChunkSizeM, context.CellSize, gridCountZ);
        const int32_t ownerX = FindOwningChunkAxis(candidate.X, cellX, axisX);
        const int32_t ownerZ = FindOwningChunkAxis(candidate.Z, cellZ, axisZ);
        if (ownerX < 0 || ownerZ < 0 || IsDominated(context, current, bSaturated))
        {
            return true;
        }
        out = candidate;
        FitScatterChunkAxis(out.X, axisX.Boundary(ownerX), axisX.ChunkSize);
        FitScatterChunkAxis(out.Z, axisZ.Boundary(ownerZ), axisZ.ChunkSize);
        chunkX = ownerX;
        chunkZ = ownerZ;
        bPlaced = true;
        return true;
    }

    bool PlaceScatterChunk(const ScatterPlacementParams& params, const ScatterSpeciesRule& rule,
                           ScatterTerrainSampler& terrain, int32_t chunkX, int32_t chunkZ,
                           uint32_t gridCountX, uint32_t gridCountZ,
                           VariableArray<ScatterCandidate>& out, ScatterPlacementStats* stats, AnsiString& error)
    {
        out.clear();
        error.clear();
        if (stats)
        {
            *stats = {};
        }
        PlacementContext context{params, rule, terrain};
        if (!PreparePlacement(context, error))
        {
            return false;
        }
        const double cellSize = context.CellSize;
        const PlacementAxis axisX(params.OriginX, terrain.GetMaxX(), params.ChunkSizeM, cellSize, gridCountX);
        const PlacementAxis axisZ(params.OriginZ, terrain.GetMaxZ(), params.ChunkSizeM, cellSize, gridCountZ);
        int64_t bx = 0, bz = 0, ex = 0, ez = 0;
        if (!ResolveCellRange(axisX, chunkX, context, bx, ex, error) ||
            !ResolveCellRange(axisZ, chunkZ, context, bz, ez, error))
        {
            return false;
        }
        if (bx > ex || bz > ez)
        {
            return true;
        }
        const uint64_t countX = static_cast<uint64_t>(ex - bx) + 1, countZ = static_cast<uint64_t>(ez - bz) + 1;
        if (countX > UINT64_MAX / countZ)
        {
            return Fail(error, "散布の調査セル数が uint64 の範囲外です");
        }
        ScatterPlacementStats result;
        for (int64_t z = bz; z <= ez; ++z)
        {
            for (int64_t x = bx; x <= ex; ++x)
            {
                ++result.ExaminedCells;
                AcceptedCell current;
                if (!EvaluateCell(context, x, z, current, result.bDensitySaturated))
                {
                    continue;
                }
                auto& candidate = current.Candidate;
                if (FindOwningChunkAxis(candidate.X, x, axisX) != chunkX ||
                    FindOwningChunkAxis(candidate.Z, z, axisZ) != chunkZ)
                {
                    continue;
                }
                ++result.AcceptedCount;
                if (IsDominated(context, current, result.bDensitySaturated))
                {
                    ++result.ThinnedCount;
                }
                else
                {
                    FitScatterChunkAxis(candidate.X, axisX.Boundary(chunkX), axisX.ChunkSize);
                    FitScatterChunkAxis(candidate.Z, axisZ.Boundary(chunkZ), axisZ.ChunkSize);
                    out.push_back(candidate);
                }
            }
        }
        std::sort(out.begin(), out.end(), IsScatterCandidateBefore);
        if (stats)
        {
            *stats = result;
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

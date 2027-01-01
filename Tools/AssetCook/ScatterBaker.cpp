// 配置の順序を保ち、候補と統計を NVSCT v0 の表にまとめる。
#include "ScatterBaker.h"
#include "Container/Map.h"
#include "Container/Set.h"

#include <algorithm>
#include <cmath>
#include <compare>
#include <cstdio>
#include <limits>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using Core::Container::VariableArray;
    using Core::Scatter::ScatterEditMissReason;
    using Core::Scatter::ScatterEditOperation;
    using Core::Scatter::ScatterEditRecord;
    namespace Asset = Core::Asset;

    namespace
    {
        bool Fail(AnsiString& error, const char8_t* message)
        {
            error = reinterpret_cast<const char*>(message);
            return false;
        }

        float Bound(double value, bool bUpper)
        {
            // float への丸めで元の候補を囲む範囲が縮まらないようにする。
            float result = static_cast<float>(value);
            if ((bUpper && result < value) || (!bUpper && result > value))
            {
                result = std::nextafter(result, bUpper ? std::numeric_limits<float>::infinity() :
                                                        -std::numeric_limits<float>::infinity());
            }
            return result;
        }

        struct ChunkSpecies
        {
            int32_t X;
            int32_t Z;
            size_t Species;

            auto operator<=>(const ChunkSpecies&) const = default;
        };

        struct Cell
        {
            int64_t X;
            int64_t Z;

            auto operator<=>(const Cell&) const = default;
        };

        struct ChunkEdits
        {
            Core::Container::Set<Cell> Removed;
            VariableArray<ScatterCandidate> Inserted;
        };

        struct ResolvedEdits
        {
            VariableArray<ScatterEditRecord> Records;
            Core::Container::Map<ChunkSpecies, ChunkEdits> ByChunk;
        };

        bool OutsideTerrain(const ScatterEditRecord& edit, double x, double z, AnsiString& error)
        {
            char position[80];
            std::snprintf(position, sizeof(position), "(%.17g, %.17g)", x, z);
            error = FormatScatterEditId(edit) + " の位置 " + position + " は地形の範囲外です";
            return false;
        }

        bool ResolveEdits(const ScatterBakeDesc& desc, ScatterTerrainSampler& terrain,
                          Asset::CookedScatterWriteDesc& output, ResolvedEdits& edits,
                          ScatterBakeStats& stats, AnsiString& error)
        {
            if (!ValidateScatterEdits(*desc.pEdits, error))
            {
                return false;
            }
            edits.Records = desc.pEdits->Records;
            std::sort(edits.Records.begin(), edits.Records.end(), [](const auto& a, const auto& b)
            {
                return CompareScatterEditId(a, b) < 0;
            });
            for (size_t i = 0; i < edits.Records.size(); ++i)
            {
                const auto& edit = edits.Records[i];
                const auto it = std::find_if(desc.Species.begin(), desc.Species.end(), [&](const auto& rule)
                {
                    return rule.Name == edit.Species;
                });
                if (it == desc.Species.end())
                {
                    stats.MissedEdits.push_back({edit, ScatterEditMissReason::UnknownSpecies});
                    continue;
                }
                if (edit.Seed != desc.Params.Seed)
                {
                    stats.MissedEdits.push_back({edit, ScatterEditMissReason::SeedChanged});
                    continue;
                }
                const size_t s = static_cast<size_t>(it - desc.Species.begin());
                auto& species = output.Species[s];
                const double spacing = ResolveScatterMinSpacing(*it);
                if (edit.MinSpacingMeters != spacing)
                {
                    stats.MissedEdits.push_back({edit, ScatterEditMissReason::SpacingChanged, spacing});
                    continue;
                }

                ScatterCandidate candidate;
                ChunkSpecies key{0, 0, s};
                if (edit.Operation != ScatterEditOperation::Add)
                {
                    bool bPlaced = false;
                    if (!PlaceScatterCell(desc.Params, *it, terrain, edit.CellX, edit.CellZ, candidate, bPlaced, error))
                    {
                        return false;
                    }
                    if (!bPlaced)
                    {
                        stats.MissedEdits.push_back({edit, ScatterEditMissReason::CellNotPlaced});
                        continue;
                    }
                    // 元の個体は、自動配置と同じ丸め前の幅で探す。
                    if (!FindScatterChunk(desc.Params, terrain, candidate.X, candidate.Z, key.X, key.Z) ||
                        static_cast<uint32_t>(key.X) >= output.GridCountX || static_cast<uint32_t>(key.Z) >= output.GridCountZ)
                    {
                        return OutsideTerrain(edit, candidate.X, candidate.Z, error);
                    }
                    edits.ByChunk[key].Removed.insert({edit.CellX, edit.CellZ});
                }
                ++stats.AppliedEditCount;
                if (edit.Operation == ScatterEditOperation::Remove)
                {
                    continue;
                }

                if (edit.bHasPosition &&
                    (edit.PositionX < terrain.GetMinX() || edit.PositionX >= terrain.GetMaxX() ||
                     edit.PositionZ < terrain.GetMinZ() || edit.PositionZ >= terrain.GetMaxZ()))
                {
                    return OutsideTerrain(edit, edit.PositionX, edit.PositionZ, error);
                }
                if (!ApplyScatterEdit(desc.Params, *it, terrain, edit, candidate, error))
                {
                    error = FormatScatterEditId(edit) + " " + error;
                    return false;
                }
                if (edit.bHasPosition)
                {
                    // 記録の位置で地形を読んでから、量子化に使う幅で行き先を決める。
                    key.X = FitScatterEditAxis(candidate.X, output.OriginX, output.ChunkSizeMeters, output.GridCountX);
                    key.Z = FitScatterEditAxis(candidate.Z, output.OriginZ, output.ChunkSizeMeters, output.GridCountZ);
                }
                if (edit.bHasScale)
                {
                    // 最小間隔は元の規則のまま。量子化の幅が変わると、同じ種の他の個体の大きさも丸めで変わり得る。
                    const float scale = static_cast<float>(candidate.Scale);
                    species.ScaleMin = std::min(species.ScaleMin, scale);
                    species.ScaleMax = std::max(species.ScaleMax, scale);
                }
                candidate.EditIndex = i;
                edits.ByChunk[key].Inserted.push_back(candidate);
            }
            return true;
        }

        void ApplyChunkEdits(const ChunkEdits& edits, VariableArray<ScatterCandidate>& candidates)
        {
            // 間引き済みの配置から除くので、周囲のセルの採否は変わらない。
            if (!edits.Removed.empty())
            {
                const auto end = std::remove_if(candidates.begin(), candidates.end(), [&](const auto& candidate)
                {
                    return edits.Removed.contains({candidate.CellX, candidate.CellZ});
                });
                candidates.erase(end, candidates.end());
            }
            if (!edits.Inserted.empty())
            {
                candidates.insert(candidates.end(), edits.Inserted.begin(), edits.Inserted.end());
                std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b)
                {
                    if (IsScatterCandidateBefore(a, b))
                    {
                        return true;
                    }
                    return !IsScatterCandidateBefore(b, a) && a.EditIndex < b.EditIndex;
                });
            }
        }
    } // namespace

    void CopyScatterSkyOccluder(const ScatterSpeciesRule& rule, Asset::CookedScatterSpecies& species)
    {
        species.SkyOccluderShape = rule.SkyOccluderShape;
        species.bSkyOccluderCanopy = rule.bSkyOccluderCanopy;
        // 正の値が float32 で 0 に丸まる場合も、正の最小値として保存する。
        const double minPositive = static_cast<double>(std::numeric_limits<float>::denorm_min());
        species.SkyOccluderRadiusMeters = static_cast<float>(rule.SkyOccluderRadiusMeters > 0.0
            ? std::max(rule.SkyOccluderRadiusMeters, minPositive) : rule.SkyOccluderRadiusMeters);
        species.SkyOccluderHeightMeters = static_cast<float>(rule.SkyOccluderHeightMeters > 0.0
            ? std::max(rule.SkyOccluderHeightMeters, minPositive) : rule.SkyOccluderHeightMeters);
        species.SkyOccluderBaseRatio = static_cast<float>(rule.SkyOccluderBaseRatio);
        species.SkyOccluderKappa = static_cast<float>(rule.SkyOccluderKappa);
    }

    bool BakeScatter(const ScatterBakeDesc& desc, const Asset::CookedTerrainData& terrain,
                     Span<const ScatterChunkCoord> onlyChunks, VariableArray<uint8_t>& outBytes,
                     ScatterBakeStats* stats, AnsiString& error)
    {
        outBytes.clear();
        error.clear();
        if (stats)
        {
            *stats = {};
        }
        const auto& params = desc.Params;
        const double tileSize = static_cast<double>(terrain.TileCells) * terrain.CellSizeM;
        const double ratio = tileSize / params.ChunkSizeM;
        if (!std::isfinite(params.ChunkSizeM) || params.ChunkSizeM <= 0.0 ||
            !std::isfinite(ratio) || ratio < 1.0 - 1e-9 ||
            std::abs(ratio - std::round(ratio)) > 1e-9 * std::abs(ratio) ||
            params.OriginX != terrain.OriginX || params.OriginZ != terrain.OriginZ)
        {
            return Fail(error, u8"散布のチャンク寸法は地形のタイル寸法の約数、原点は地形と同じ値が必要です");
        }
        if (desc.Species.empty() || desc.Species.size() > Asset::CookedScatterFormatV0::MaxSpeciesCount)
        {
            return Fail(error, u8"散布の種数が形式の範囲外です");
        }
        const double gridX = std::ceil(static_cast<double>(terrain.CellCountX) * terrain.CellSizeM / params.ChunkSizeM);
        const double gridZ = std::ceil(static_cast<double>(terrain.CellCountZ) * terrain.CellSizeM / params.ChunkSizeM);
        if (!std::isfinite(gridX) || !std::isfinite(gridZ) || gridX < 1 || gridZ < 1 ||
            gridX > INT32_MAX || gridZ > INT32_MAX)
        {
            return Fail(error, u8"散布のチャンク格子が配置の座標範囲外です");
        }
        Asset::CookedScatterWriteDesc output;
        output.Seed = params.Seed;
        output.TerrainCookedHash = desc.TerrainCookedHash;
        output.ChunkSizeMeters = static_cast<float>(params.ChunkSizeM);
        output.OriginX = terrain.OriginX;
        output.OriginZ = terrain.OriginZ;
        output.GridCountX = static_cast<uint32_t>(gridX);
        output.GridCountZ = static_cast<uint32_t>(gridZ);
        if (!std::isfinite(output.ChunkSizeMeters) || output.ChunkSizeMeters <= 0.0f)
        {
            return Fail(error, u8"散布のチャンク寸法を形式の float で表せません");
        }
        for (const auto& rule : desc.Species)
        {
            if (rule.LodMeshLogicalPaths.empty() || rule.LodMeshLogicalPaths.size() > Asset::CookedScatterFormatV0::MaxLodCount ||
                !std::isfinite(rule.ScaleMin) || !std::isfinite(rule.ScaleMax) || rule.ScaleMin <= 0 || rule.ScaleMax < rule.ScaleMin)
            {
                return Fail(error, u8"散布の LOD 数または拡大範囲が不正です");
            }
            Asset::CookedScatterSpecies species;
            species.Name = rule.Name;
            species.RenderPath = rule.RenderPath;
            species.LodCount = static_cast<uint32_t>(rule.LodMeshLogicalPaths.size());
            for (uint32_t lod = 0; lod < species.LodCount; ++lod)
            {
                species.LodPaths[lod] = rule.LodMeshLogicalPaths[lod];
            }
            species.MeshRadiusMeters = static_cast<float>(rule.MeshRadiusM);
            species.MinSpacingMeters = static_cast<float>(ResolveScatterMinSpacing(rule));
            species.ScaleMin = static_cast<float>(rule.ScaleMin);
            species.ScaleMax = static_cast<float>(rule.ScaleMax);
            species.SlopeFollow = static_cast<float>(rule.SlopeFollow);
            species.BrightnessVariation = static_cast<float>(rule.BrightnessVariation);
            species.WindStiffness = static_cast<float>(rule.WindStiffness);
            species.WindPhaseSeed = static_cast<uint32_t>(rule.WindPhaseSeed);
            species.Flags = rule.bCollision ? 1u : 0u;
            CopyScatterSkyOccluder(rule, species);
            output.Species.push_back(species);
        }
        VariableArray<ScatterChunkCoord> chunks;
        if (onlyChunks.empty())
        {
            if (gridX * gridZ > UINT32_MAX)
            {
                return Fail(error, u8"散布の全チャンク数が形式の範囲外です");
            }
            for (uint32_t z = 0; z < output.GridCountZ; ++z)
            {
                for (uint32_t x = 0; x < output.GridCountX; ++x)
                {
                    chunks.push_back({static_cast<int32_t>(x), static_cast<int32_t>(z)});
                }
            }
        }
        else
        {
            for (const auto& coord : onlyChunks)
            {
                if (coord.ChunkX < 0 || coord.ChunkZ < 0 || coord.ChunkX >= gridX || coord.ChunkZ >= gridZ)
                {
                    return Fail(error, u8"選択した散布チャンクが地形の格子外です");
                }
                chunks.push_back(coord);
            }
            std::sort(chunks.begin(), chunks.end(), [](const auto& a, const auto& b)
            {
                return a.ChunkZ != b.ChunkZ ? a.ChunkZ < b.ChunkZ : a.ChunkX < b.ChunkX;
            });
            const auto end = std::unique(chunks.begin(), chunks.end(), [](const auto& a, const auto& b)
            {
                return a.ChunkX == b.ChunkX && a.ChunkZ == b.ChunkZ;
            });
            chunks.resize(static_cast<size_t>(end - chunks.begin()));
        }
        ScatterTerrainSampler sampler;
        if (!sampler.Initialize(terrain, error))
        {
            return false;
        }
        ScatterBakeStats result;
        result.Species.resize(desc.Species.size());
        ResolvedEdits edits;
        if (desc.pEdits && !desc.pEdits->Records.empty() && !ResolveEdits(desc, sampler, output, edits, result, error))
        {
            return false;
        }
        VariableArray<VariableArray<ScatterCandidate>> candidates;
        candidates.resize(desc.Species.size());
        for (const auto& coord : chunks)
        {
            Asset::CookedScatterChunk chunk;
            chunk.ChunkX = static_cast<uint32_t>(coord.ChunkX);
            chunk.ChunkZ = static_cast<uint32_t>(coord.ChunkZ);
            bool bHasBounds = false;
            for (size_t s = 0; s < desc.Species.size(); ++s)
            {
                ScatterPlacementStats placement;
                if (!PlaceScatterChunk(params, desc.Species[s], sampler, coord.ChunkX, coord.ChunkZ, candidates[s], &placement, error))
                {
                    return false;
                }
                if (!edits.ByChunk.empty())
                {
                    const auto it = edits.ByChunk.find({coord.ChunkX, coord.ChunkZ, s});
                    if (it != edits.ByChunk.end())
                    {
                        ApplyChunkEdits(it->second, candidates[s]);
                    }
                }
                auto& total = result.Species[s];
                total.InstanceCount += candidates[s].size();
                total.ExaminedCells += placement.ExaminedCells;
                total.ThinnedCount += placement.ThinnedCount;
                total.bDensitySaturated |= placement.bDensitySaturated;
                for (const auto& candidate : candidates[s])
                {
                    const double position[] = {candidate.X, candidate.Y, candidate.Z};
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        const float lower = Bound(position[axis], false), upper = Bound(position[axis], true);
                        chunk.AabbMin[axis] = bHasBounds ? std::min(chunk.AabbMin[axis], lower) : lower;
                        chunk.AabbMax[axis] = bHasBounds ? std::max(chunk.AabbMax[axis], upper) : upper;
                    }
                    bHasBounds = true;
                }
            }
            chunk.MinY = chunk.AabbMin[1];
            chunk.MaxY = chunk.AabbMax[1];
            output.Chunks.push_back(chunk);
            for (size_t s = 0; s < desc.Species.size(); ++s)
            {
                output.SpeciesRanges.push_back({output.Instances.size(), candidates[s].size()});
                for (const auto& candidate : candidates[s])
                {
                    Asset::ScatterInstanceValue value;
                    value.PositionX = candidate.X;
                    value.PositionY = candidate.Y;
                    value.PositionZ = candidate.Z;
                    value.YawRadians = static_cast<float>(candidate.Yaw);
                    value.Scale = static_cast<float>(candidate.Scale);
                    value.Rank = candidate.Rank;
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        value.Normal[axis] = candidate.Normal[axis];
                        value.Tint[axis] = candidate.Tint[axis] / 255.0f;
                    }
                    value.Dry = candidate.Dry / 255.0f;
                    Asset::InstanceRecord16 record;
                    if (!Asset::EncodeScatterInstance(value, chunk, output.Species[s], output.ChunkSizeMeters,
                                                       output.OriginX, output.OriginZ, record))
                    {
                        if (candidate.EditIndex != SIZE_MAX)
                        {
                            error = FormatScatterEditId(edits.Records[candidate.EditIndex]) + " を NVSCT のレコードへ量子化できません";
                            return false;
                        }
                        return Fail(error, u8"散布の候補を NVSCT のレコードへ量子化できません");
                    }
                    if (candidate.EditIndex != SIZE_MAX)
                    {
                        const auto& edit = edits.Records[candidate.EditIndex];
                        output.EditedInstances.push_back({output.Instances.size(), edit.CellX, edit.CellZ, edit.Name});
                    }
                    output.Instances.push_back(record);
                }
            }
        }
        if (Asset::WriteCookedScatter(output, outBytes) != Asset::CookedScatterWriteStatus::Success)
        {
            return Fail(error, u8"散布の表を NVSCT v0 へ書き出せません");
        }
        if (stats)
        {
            *stats = std::move(result);
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

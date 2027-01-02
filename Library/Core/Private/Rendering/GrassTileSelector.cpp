#include "Rendering/GrassTileSelector.h"

#include "Rendering/Terrain/TerrainHeightField.h"
#include "Thread/JobSystem.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        size_t FindChunkIndex(const GrassFieldRenderData& field, int32_t cx, int32_t cz)
        {
            size_t first = 0;
            size_t last = field.Chunks.size();
            while (first < last)
            {
                const size_t middle = first + ((last - first) >> 1);
                const auto& chunk = field.Chunks[middle];
                if (chunk.ChunkZ < cz || (chunk.ChunkZ == cz && chunk.ChunkX < cx))
                {
                    first = middle + 1;
                }
                else
                {
                    last = middle;
                }
            }
            if (first < field.Chunks.size() && field.Chunks[first].ChunkX == cx && field.Chunks[first].ChunkZ == cz)
            {
                return first;
            }
            return field.Chunks.size();
        }

        float DistanceToInterval(float position, float minimum, float maximum)
        {
            if (position < minimum)
            {
                return minimum - position;
            }
            return position > maximum ? position - maximum : 0.0f;
        }

        void SelectTileRows(const GrassFieldRenderData& field, const GrassGenerateSettings& settings,
            const GrassTileSelectionInput& input, const Container::VariableArray<uint8_t>& chunkMaxDensities,
            float tileSize, uint32_t tilesPerChunk, int32_t minTileX, int32_t maxTileX,
            float halfTile, float centerY, float radius, const Terrain::TerrainHeightField* heightField,
            float maxHeight, int64_t firstTileZ, int64_t endTileZ, Container::VariableArray<GrassTileInfo>& outTiles)
        {
            // ループ変数だけ広げ、int32_t の最大座標でも終端の加算を安全に行う。
            for (int64_t tileZ = firstTileZ; tileZ < endTileZ; ++tileZ)
            {
                for (int64_t tileX = minTileX; tileX <= maxTileX; ++tileX)
                {
                    const int32_t cx = GrassFloorDiv(static_cast<int32_t>(tileX), tilesPerChunk);
                    const int32_t cz = GrassFloorDiv(static_cast<int32_t>(tileZ), tilesPerChunk);
                    const size_t chunkIndex = FindChunkIndex(field, cx, cz);
                    if (chunkIndex == field.Chunks.size() || chunkMaxDensities[chunkIndex] == 0)
                    {
                        continue;
                    }

                    const float originX = static_cast<float>(tileX) * tileSize;
                    const float originZ = static_cast<float>(tileZ) * tileSize;
                    GrassTileHeightWindow window;
                    if (heightField && !ComputeGrassTileHeightWindow(*heightField, originX, originZ, tileSize, window))
                    {
                        continue;
                    }

                    const float dx = DistanceToInterval(input.CameraPosition.x, originX, originX + tileSize);
                    const float dz = DistanceToInterval(input.CameraPosition.z, originZ, originZ + tileSize);
                    const float minY = window.MinHeight;
                    const float topY = window.MaxHeight + maxHeight;
                    const float dy = heightField ? DistanceToInterval(input.CameraPosition.y, minY, topY) : 0.0f;
                    const float distance = heightField ? std::sqrt(dx * dx + dy * dy + dz * dz)
                                                       : std::sqrt(dx * dx + dz * dz);
                    uint32_t band = 0;
                    while (band < kGrassLodCount && distance > settings.BandMaxDistanceMeters[band])
                    {
                        ++band;
                    }
                    if (band == kGrassLodCount)
                    {
                        continue;
                    }

                    float tileCenterY = centerY;
                    float tileRadius = radius;
                    if (heightField)
                    {
                        tileCenterY = (minY + topY) * 0.5f;
                        const float halfRange = (topY - minY) * 0.5f;
                        tileRadius = std::sqrt(2.0f * halfTile * halfTile + halfRange * halfRange) + maxHeight;
                    }

                    const float centerX = originX + halfTile;
                    const float centerZ = originZ + halfTile;
                    bool bOutside = false;
                    for (const auto& plane : input.FrustumPlanes)
                    {
                        if (plane[0] * centerX + plane[1] * tileCenterY + plane[2] * centerZ + plane[3] < -tileRadius)
                        {
                            bOutside = true;
                            break;
                        }
                    }
                    if (bOutside)
                    {
                        continue;
                    }

                    GrassTileInfo tile{};
                    tile.OriginX = originX;
                    tile.OriginZ = originZ;
                    tile.GroundY = settings.GroundHeightMeters;
                    tile.Band = band;
                    tile.LayerIndex = GrassWindowLayerIndex(cx, cz, input.WindowSize);
                    tile.TileX = static_cast<int32_t>(tileX);
                    tile.TileZ = static_cast<int32_t>(tileZ);
                    if (heightField)
                    {
                        tile.Flags = kGrassTileFlagHeightField;
                        tile.HeightFirstColumn = window.FirstColumn;
                        tile.HeightFirstRow = window.FirstRow;
                        tile.HeightSize = window.Columns | (window.Rows << 16u);
                    }
                    outTiles.push_back(tile);
                }
            }
        }
    } // namespace

    void GrassTileSelector::UpdateDensityCache(const GrassFieldRenderData& field)
    {
        if (m_CachedField == &field && m_CachedContentRevision == field.ContentRevision &&
            m_CachedFieldId == field.FieldId && m_CachedLayerAPixels == field.LayerAPixels.data() &&
            m_ChunkMaxDensities.size() == field.Chunks.size() &&
            m_CachedLayerAByteCount == field.LayerAPixels.size() && m_CachedLayerAResolution == field.LayerAResolution)
        {
            return;
        }

        const bool bCanReuse = field.FieldId != 0 && field.FieldId == m_CachedFieldId &&
            field.LayerAResolution == m_CachedLayerAResolution;
        const auto previousEnd = m_CachedChunkDensities.cend();
        auto previous = bCanReuse ? m_CachedChunkDensities.cbegin() : previousEnd;

        m_ChunkMaxDensities.clear();
        m_ChunkMaxDensities.reserve(field.Chunks.size());
        m_NextChunkDensities.reserve(field.Chunks.size());
        const uint64_t pixelCount = static_cast<uint64_t>(field.LayerAResolution) * field.LayerAResolution;
        for (const auto& chunk : field.Chunks)
        {
            // 版が同じでも画素の位置や領域の大きさは変わり得る。
            const uint64_t offset = chunk.LayerAByteOffset;
            const bool bHasPixels = offset <= field.LayerAPixels.size() &&
                pixelCount <= (field.LayerAPixels.size() - offset) / 4;

            // 両方とも (ChunkZ, ChunkX) 順なので、今の座標より前の記録はもう使わない。
            while (previous != previousEnd && (previous->ChunkZ < chunk.ChunkZ ||
                (previous->ChunkZ == chunk.ChunkZ && previous->ChunkX < chunk.ChunkX)))
            {
                ++previous;
            }

            uint8_t maximum = 0;
            if (bHasPixels && previous != previousEnd && previous->bReusable &&
                previous->ChunkZ == chunk.ChunkZ && previous->ChunkX == chunk.ChunkX &&
                previous->ContentRevision == chunk.ContentRevision)
            {
                maximum = previous->MaxDensity;
            }
            else if (bHasPixels)
            {
                for (uint64_t pixel = 0; pixel < pixelCount; ++pixel)
                {
                    const uint8_t density = field.LayerAPixels[static_cast<size_t>(offset + pixel * 4)];
                    if (density > maximum)
                    {
                        maximum = density;
                    }
                }
            }
            m_ChunkMaxDensities.push_back(maximum);
            m_NextChunkDensities.push_back({chunk.ChunkX, chunk.ChunkZ, chunk.ContentRevision, maximum, bHasPixels});
        }
        m_CachedChunkDensities.swap(m_NextChunkDensities);
        m_NextChunkDensities.clear();
        m_CachedField = &field;
        m_CachedFieldId = field.FieldId;
        m_CachedLayerAPixels = field.LayerAPixels.data();
        m_CachedContentRevision = field.ContentRevision;
        m_CachedLayerAByteCount = field.LayerAPixels.size();
        m_CachedLayerAResolution = field.LayerAResolution;
    }

    uint32_t GrassTileSelector::Select(const GrassFieldRenderData& field, const GrassGenerateSettings& settings,
        const GrassTileSelectionInput& input, Container::VariableArray<GrassTileInfo>& outTiles)
    {
        outTiles.clear();
        assert(input.WindowSize > 0);
        if (input.WindowSize == 0)
        {
            return 0;
        }
        UpdateDensityCache(field);
        if (field.Chunks.empty())
        {
            return 0;
        }

        const Terrain::TerrainHeightField* heightField = GetGrassGroundHeightField(field.GroundHeightField.get(), settings);
        const float tileSize = settings.TileSizeMeters;
        const uint32_t tilesPerChunk = static_cast<uint32_t>(std::round(field.ChunkSizeMeters / tileSize));
        assert(tilesPerChunk > 0 && tilesPerChunk <= 0x7fffffffu);
        const double maxDistance = settings.BandMaxDistanceMeters[2];
        // 下端にちょうど接する隣のタイルも含め、帯の距離の等号を保つ。
        const int32_t minTileX = static_cast<int32_t>(std::ceil((input.CameraPosition.x - maxDistance) / tileSize) - 1.0);
        const int32_t minTileZ = static_cast<int32_t>(std::ceil((input.CameraPosition.z - maxDistance) / tileSize) - 1.0);
        const int32_t maxTileX = static_cast<int32_t>(std::floor((input.CameraPosition.x + maxDistance) / tileSize));
        const int32_t maxTileZ = static_cast<int32_t>(std::floor((input.CameraPosition.z + maxDistance) / tileSize));

        float maxHeight = field.Species.empty() ? 1.0f : field.Species[0].HeightMaxMeters;
        for (const auto& species : field.Species)
        {
            if (species.HeightMaxMeters > maxHeight)
            {
                maxHeight = species.HeightMaxMeters;
            }
        }
        const float halfTile = tileSize * 0.5f;
        const float halfHeight = maxHeight * 0.5f;
        const float centerY = settings.GroundHeightMeters + halfHeight;
        const float radius = std::sqrt(2.0f * halfTile * halfTile + halfHeight * halfHeight) + maxHeight;

        const int64_t rowCount = maxTileZ >= minTileZ ? static_cast<int64_t>(maxTileZ) - minTileZ + 1 : 0;
        const int64_t columnCount = maxTileX >= minTileX ? static_cast<int64_t>(maxTileX) - minTileX + 1 : 0;
        const uint64_t maxCandidateCount = std::numeric_limits<uint64_t>::max();
        // 座標の全範囲を走査すると候補数が uint64_t の上限を超えるため、上限で頭打ちにする。
        const uint64_t candidateCount = columnCount != 0 &&
            static_cast<uint64_t>(rowCount) > maxCandidateCount / static_cast<uint64_t>(columnCount)
            ? maxCandidateCount : static_cast<uint64_t>(rowCount) * static_cast<uint64_t>(columnCount);
        const int64_t rowsPerChunk = m_ParallelSettings.RowsPerChunk == 0 ? 1 : m_ParallelSettings.RowsPerChunk;
        const size_t chunkCount = static_cast<size_t>((rowCount + rowsPerChunk - 1) / rowsPerChunk);
        const int64_t endTileZ = static_cast<int64_t>(maxTileZ) + 1;

        if (m_ParallelSettings.MinCandidateTileCount == maxCandidateCount ||
            candidateCount < m_ParallelSettings.MinCandidateTileCount || chunkCount <= 1)
        {
            SelectTileRows(field, settings, input, m_ChunkMaxDensities, tileSize, tilesPerChunk,
                minTileX, maxTileX, halfTile, centerY, radius, heightField, maxHeight, minTileZ, endTileZ, outTiles);
        }
        else
        {
            if (m_ChunkTiles.size() < chunkCount)
            {
                m_ChunkTiles.resize(chunkCount);
            }
            NorvesLib::Thread::JobSystem::Get().ParallelFor(chunkCount, 1, [&](size_t chunk)
            {
                auto& chunkTiles = m_ChunkTiles[chunk];
                chunkTiles.clear();
                const int64_t firstChunkTileZ = static_cast<int64_t>(minTileZ) +
                    static_cast<int64_t>(chunk) * rowsPerChunk;
                const int64_t endChunkTileZ = std::min(firstChunkTileZ + rowsPerChunk, endTileZ);
                SelectTileRows(field, settings, input, m_ChunkMaxDensities, tileSize, tilesPerChunk,
                    minTileX, maxTileX, halfTile, centerY, radius, heightField, maxHeight,
                    firstChunkTileZ, endChunkTileZ, chunkTiles);
            });

            size_t selectedCount = 0;
            for (size_t chunk = 0; chunk < chunkCount; ++chunk)
            {
                selectedCount += m_ChunkTiles[chunk].size();
            }
            outTiles.reserve(selectedCount);
            for (size_t chunk = 0; chunk < chunkCount; ++chunk)
            {
                const auto& chunkTiles = m_ChunkTiles[chunk];
                outTiles.insert(outTiles.end(), chunkTiles.begin(), chunkTiles.end());
            }
        }
        return static_cast<uint32_t>(outTiles.size());
    }
} // namespace NorvesLib::Core::Rendering

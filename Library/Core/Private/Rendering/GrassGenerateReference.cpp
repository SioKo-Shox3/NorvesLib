#include "Rendering/GrassGenerateReference.h"

#include "Rendering/MegaGeometryPass.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Math/MatrixUtils.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>

// 判定の手前で積と和を融合させない。シェーダー側も対応する式へ precise を付ける。
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
#endif

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        float Lerp(float a, float b, float fraction)
        {
            return a + (b - a) * fraction;
        }

        bool ViewClearanceIsActive(const ViewClearanceGpuData& c)
        {
            return c.Control[1] != 0.0f && c.Control[0] > 0.0f;
        }

        float ViewClearanceSmoothStep(float start, float end, float value)
        {
            if (end <= start)
            {
                return value < start ? 0.0f : 1.0f;
            }
            const float x = GrassSaturate((value - start) / (end - start));
            return (x * x) * (3.0f - 2.0f * x);
        }

        float ViewClearanceVisibility(const ViewClearanceGpuData& c, const Math::Vector3& p)
        {
            if (!ViewClearanceIsActive(c))
            {
                return 1.0f;
            }

            const float dx = p.x - c.CameraRadius[0];
            const float dy = p.y - c.CameraRadius[1];
            const float dz = p.z - c.CameraRadius[2];
            const float ax = c.TargetRadius[0] - c.CameraRadius[0];
            const float ay = c.TargetRadius[1] - c.CameraRadius[1];
            const float az = c.TargetRadius[2] - c.CameraRadius[2];
            const float lengthSquared = (ax * ax + ay * ay) + az * az;
            float clearance = 1.0f;
            if (lengthSquared > 1.0e-12f)
            {
                const float t = ((dx * ax + dy * ay) + dz * az) / lengthSquared;
                if (t >= 0.0f && t <= 1.0f)
                {
                    const float radius = c.CameraRadius[3] + (c.TargetRadius[3] - c.CameraRadius[3]) * t;
                    if (radius > 0.0f)
                    {
                        const float offsetX = dx - t * ax;
                        const float offsetY = dy - t * ay;
                        const float offsetZ = dz - t * az;
                        const float distance = std::sqrt((offsetX * offsetX + offsetY * offsetY) + offsetZ * offsetZ);
                        const float featherEnd = radius * (1.0f + c.Shape[0]);
                        clearance = ViewClearanceSmoothStep(radius, featherEnd, distance);
                    }
                }
            }
            const float cameraDistance = std::sqrt((dx * dx + dy * dy) + dz * dz);
            const float nearFade = ViewClearanceSmoothStep(c.Shape[1], c.Shape[2], cameraDistance);
            const float visibility = std::min(clearance, nearFade);
            return 1.0f - c.Control[0] * (1.0f - visibility);
        }

        // シェーダーと同じ中央値を使い、除算と平方根を使わず境界を判定する。
        bool ViewClearanceKeep(const ViewClearanceGpuData& c, const Math::Vector3& p, float u, float g)
        {
            if (!ViewClearanceIsActive(c))
            {
                return true;
            }
            const float dx = p.x - c.CameraRadius[0];
            const float dy = p.y - c.CameraRadius[1];
            const float dz = p.z - c.CameraRadius[2];
            const float dist2 = (dx * dx + dy * dy) + dz * dz;
            const float nearT = c.Shape[1] + (c.Shape[2] - c.Shape[1]) * u;
            const float nearT2 = nearT * nearT;
            const bool bNearPass = dist2 >= nearT2;
            const float ax = c.TargetRadius[0] - c.CameraRadius[0];
            const float ay = c.TargetRadius[1] - c.CameraRadius[1];
            const float az = c.TargetRadius[2] - c.CameraRadius[2];
            const float L2 = (ax * ax + ay * ay) + az * az;
            const float D = (dx * ax + dy * ay) + dz * az;
            bool bClearPass = true;
            if (L2 > 1.0e-12f && D >= 0.0f && D <= L2)
            {
                const float rL = c.CameraRadius[3] * L2 + (c.TargetRadius[3] - c.CameraRadius[3]) * D;
                if (rL > 0.0f)
                {
                    const float perp = dist2 * L2 - D * D;
                    const float lhs = perp * L2;
                    const float k = rL * (1.0f + c.Shape[0] * u);
                    const float k2 = k * k;
                    bClearPass = lhs >= k2;
                }
            }
            if (bNearPass && bClearPass)
            {
                return true;
            }
            return !(g < c.Control[0]);
        }

        int32_t ClampPixel(int32_t value, uint32_t resolution)
        {
            if (value < 0)
            {
                return 0;
            }
            const int32_t last = static_cast<int32_t>(resolution - 1);
            return value > last ? last : value;
        }

        const GrassFieldChunkRenderData* FindChunk(const GrassFieldRenderData& field, int32_t cx, int32_t cz)
        {
            // 描画データは ChunkZ、ChunkX の昇順。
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
                return &field.Chunks[first];
            }
            return nullptr;
        }

        const uint8_t* ReadPixel(const uint8_t* pixels, int32_t x, int32_t z, uint32_t resolution)
        {
            // GrassField::ReadPixel と同じく行が +Z、行内が +X。隣のチャンクは読まない。
            const uint64_t offset = (static_cast<uint64_t>(ClampPixel(z, resolution)) * resolution +
                                     ClampPixel(x, resolution)) * 4;
            return pixels + offset;
        }

        void SampleLayerA(const uint8_t* pixels, uint32_t resolution, float invPixelWidth,
                          float localX, float localZ, float& red, float& green, uint32_t& speciesId)
        {
            // GrassField::SampleLayer と同じ画素中心。共有する逆数を掛け、シェーダーは precise を付ける。
            const float u = localX * invPixelWidth - 0.5f;
            const float v = localZ * invPixelWidth - 0.5f;
            const int32_t i = static_cast<int32_t>(std::floor(u));
            const int32_t j = static_cast<int32_t>(std::floor(v));
            const float fractionX = u - static_cast<float>(i);
            const float fractionZ = v - static_cast<float>(j);
            const uint8_t* p00 = ReadPixel(pixels, i, j, resolution);
            const uint8_t* p10 = ReadPixel(pixels, i + 1, j, resolution);
            const uint8_t* p01 = ReadPixel(pixels, i, j + 1, resolution);
            const uint8_t* p11 = ReadPixel(pixels, i + 1, j + 1, resolution);
            float channels[2];
            for (uint32_t channel = 0; channel < 2; ++channel)
            {
                const float row0 = Lerp(static_cast<float>(p00[channel]), static_cast<float>(p10[channel]), fractionX);
                const float row1 = Lerp(static_cast<float>(p01[channel]), static_cast<float>(p11[channel]), fractionX);
                channels[channel] = Lerp(row0, row1, fractionZ);
            }
            red = channels[0];
            green = channels[1];

            // GrassField::Sample と同じ最近傍。A は補間せず、画素中心間の中点で次の画素へ進む。
            const int32_t nearestX = static_cast<int32_t>(std::floor(localX * invPixelWidth));
            const int32_t nearestZ = static_cast<int32_t>(std::floor(localZ * invPixelWidth));
            speciesId = ReadPixel(pixels, nearestX, nearestZ, resolution)[3] & 63u;
        }

        float SampleLayerB(const uint8_t* pixels, uint32_t resolution, float invPixelWidth,
                           float localX, float localZ)
        {
            if (pixels == nullptr || resolution == 0)
            {
                return 0.0f;
            }
            const float u = localX * invPixelWidth - 0.5f;
            const float v = localZ * invPixelWidth - 0.5f;
            const int32_t i = static_cast<int32_t>(std::floor(u));
            const int32_t j = static_cast<int32_t>(std::floor(v));
            const float fractionX = u - static_cast<float>(i);
            const float fractionZ = v - static_cast<float>(j);
            const uint8_t* p00 = ReadPixel(pixels, i, j, resolution);
            const uint8_t* p10 = ReadPixel(pixels, i + 1, j, resolution);
            const uint8_t* p01 = ReadPixel(pixels, i, j + 1, resolution);
            const uint8_t* p11 = ReadPixel(pixels, i + 1, j + 1, resolution);
            const float row0 = GrassLerp(static_cast<float>(p00[3]), static_cast<float>(p10[3]), fractionX);
            const float row1 = GrassLerp(static_cast<float>(p01[3]), static_cast<float>(p11[3]), fractionX);
            return GrassLerp(row0, row1, fractionZ) * kGrassInv255;
        }

        float SampleDrynessReferenceLayer(const float* values, uint32_t resolution, float u, float v)
        {
            if (values == nullptr || resolution == 0)
            {
                return 0.0f;
            }
            // 正規化座標の画素中心と ClampToEdge を、明示的な四点補間で再現する。
            const float texelX = u * static_cast<float>(resolution) - 0.5f;
            const float texelZ = v * static_cast<float>(resolution) - 0.5f;
            const int32_t i = static_cast<int32_t>(std::floor(texelX));
            const int32_t j = static_cast<int32_t>(std::floor(texelZ));
            const float fractionX = texelX - static_cast<float>(i);
            const float fractionZ = texelZ - static_cast<float>(j);
            const size_t x0 = static_cast<size_t>(ClampPixel(i, resolution));
            const size_t x1 = static_cast<size_t>(ClampPixel(i + 1, resolution));
            const size_t z0 = static_cast<size_t>(ClampPixel(j, resolution));
            const size_t z1 = static_cast<size_t>(ClampPixel(j + 1, resolution));
            const float row0 = GrassLerp(values[z0 * resolution + x0], values[z0 * resolution + x1], fractionX);
            const float row1 = GrassLerp(values[z1 * resolution + x0], values[z1 * resolution + x1], fractionX);
            return GrassLerp(row0, row1, fractionZ);
        }

        float ComputeKeepFraction(float distanceSquared, const GrassGenerateConstants& constants)
        {
            if (distanceSquared > constants.BandMaxDistanceSquared[2] || distanceSquared > constants.KeepDistanceSquared[3])
            {
                return 0.0f;
            }
            if (distanceSquared <= constants.KeepDistanceSquared[0])
            {
                return constants.KeepFractions[0];
            }
            for (uint32_t knot = 1; knot < 4; ++knot)
            {
                if (distanceSquared <= constants.KeepDistanceSquared[knot])
                {
                    const float fraction = (distanceSquared - constants.KeepDistanceSquared[knot - 1]) *
                        constants.KeepInvSpanSquared[knot - 1];
                    // 二乗距離の折れ線。シェーダーは precise を付け、mix に置き換えない。
                    return Lerp(constants.KeepFractions[knot - 1], constants.KeepFractions[knot], fraction);
                }
            }
            return constants.KeepFractions[3];
        }

        float ComputeFade(float distance, const GrassGenerateConstants& constants)
        {
            const float end = constants.BandMaxDistanceMeters[2];
            const float start = constants.TileChunkFadeFacing[2] * end;
            const float t = GrassSaturate((distance - start) * constants.SamplingAndFacing[3]);
            // GLSL の smoothstep と同じ式を明記し、量子化まで演算順を保つ。
            const float smooth = (t * t) * (3.0f - 2.0f * t);
            return 1.0f - smooth;
        }
    } // namespace

    const Terrain::TerrainHeightField* GetGrassGroundHeightField(const Terrain::TerrainHeightField* heightFieldOrNull,
        const GrassGenerateSettings& settings)
    {
        if (heightFieldOrNull == nullptr || !heightFieldOrNull->IsGrid())
        {
            return nullptr;
        }

        const Terrain::TerrainGridLayout grid = heightFieldOrNull->GetGridLayout();
        if (grid.Columns < 2u || grid.Rows < 2u || !std::isfinite(grid.Spacing) || grid.Spacing <= 0.0)
        {
            return nullptr;
        }
        const double maxVertices = std::ceil(settings.TileSizeMeters / grid.Spacing) + 2.0;
        return maxVertices <= kGrassMaxTileHeightAxis ? heightFieldOrNull : nullptr;
    }

    bool ComputeGrassTileHeightWindow(const Terrain::TerrainHeightField& heightField, float originX, float originZ,
        float tileSize, GrassTileHeightWindow& outWindow)
    {
        const Terrain::TerrainGridLayout grid = heightField.GetGridLayout();
        const double u0 = (static_cast<double>(originX) - grid.FirstX) / grid.Spacing;
        const double u1 = (static_cast<double>(originX) + tileSize - grid.FirstX) / grid.Spacing;
        const double v0 = (static_cast<double>(originZ) - grid.FirstZ) / grid.Spacing;
        const double v1 = (static_cast<double>(originZ) + tileSize - grid.FirstZ) / grid.Spacing;
        const uint32_t lastColumn = grid.Columns - 1u;
        const uint32_t lastRow = grid.Rows - 1u;
        if (u1 < 0.0 || u0 > lastColumn || v1 < 0.0 || v0 > lastRow)
        {
            return false;
        }

        const uint32_t c0 = static_cast<uint32_t>(std::clamp(std::floor(u0), 0.0, static_cast<double>(lastColumn - 1u)));
        const uint32_t c1 = static_cast<uint32_t>(std::clamp(std::ceil(u1), static_cast<double>(c0 + 1u),
                                                           static_cast<double>(lastColumn)));
        const uint32_t r0 = static_cast<uint32_t>(std::clamp(std::floor(v0), 0.0, static_cast<double>(lastRow - 1u)));
        const uint32_t r1 = static_cast<uint32_t>(std::clamp(std::ceil(v1), static_cast<double>(r0 + 1u),
                                                           static_cast<double>(lastRow)));
        const uint32_t columns = c1 - c0 + 1u;
        const uint32_t rows = r1 - r0 + 1u;
        if (columns > kGrassMaxTileHeightAxis || rows > kGrassMaxTileHeightAxis)
        {
            return false;
        }

        float minHeight = std::numeric_limits<float>::infinity();
        float maxHeight = -std::numeric_limits<float>::infinity();
        for (uint32_t row = r0; row <= r1; ++row)
        {
            for (uint32_t column = c0; column <= c1; ++column)
            {
                const float height = heightField.GetGridVertexHeight(column, row);
                minHeight = std::min(minHeight, height);
                maxHeight = std::max(maxHeight, height);
            }
        }
        outWindow = {c0, r0, columns, rows, minHeight, maxHeight};
        return true;
    }

    void AppendGrassTileHeights(const Terrain::TerrainHeightField& heightField, GrassTileInfo* tiles,
        uint32_t tileCount, Container::VariableArray<float>& outHeights)
    {
        for (uint32_t tileIndex = 0; tileIndex < tileCount; ++tileIndex)
        {
            GrassTileInfo& tile = tiles[tileIndex];
            if ((tile.Flags & kGrassTileFlagHeightField) == 0u)
            {
                continue;
            }

            tile.HeightOffset = static_cast<uint32_t>(outHeights.size());
            const uint32_t columns = tile.HeightSize & 0xFFFFu;
            const uint32_t rows = tile.HeightSize >> 16u;
            for (uint32_t row = 0; row < rows; ++row)
            {
                for (uint32_t column = 0; column < columns; ++column)
                {
                    outHeights.push_back(heightField.GetGridVertexHeight(
                        tile.HeightFirstColumn + column, tile.HeightFirstRow + row));
                }
            }
        }
    }

    void SetGrassHeightGrid(GrassGenerateConstants& constants, const Terrain::TerrainHeightField* heightFieldOrNull)
    {
        if (heightFieldOrNull == nullptr)
        {
            std::fill_n(constants.HeightGrid, 4, 0.0f);
            return;
        }

        const Terrain::TerrainGridLayout grid = heightFieldOrNull->GetGridLayout();
        constants.HeightGrid[0] = static_cast<float>(grid.FirstX);
        constants.HeightGrid[1] = static_cast<float>(grid.FirstZ);
        constants.HeightGrid[2] = static_cast<float>(grid.Spacing);
        constants.HeightGrid[3] = static_cast<float>(1.0 / grid.Spacing);
    }

    bool SampleGrassTileHeight(const GrassGenerateConstants& constants, const GrassTileInfo& tile,
        const float* heights, float x, float z, float& outHeight)
    {
        const float windowX = constants.HeightGrid[0] + static_cast<float>(tile.HeightFirstColumn) * constants.HeightGrid[2];
        const float windowZ = constants.HeightGrid[1] + static_cast<float>(tile.HeightFirstRow) * constants.HeightGrid[2];
        const float u = (x - windowX) * constants.HeightGrid[3];
        const float v = (z - windowZ) * constants.HeightGrid[3];
        const uint32_t columns = tile.HeightSize & 0xFFFFu;
        const uint32_t rows = tile.HeightSize >> 16u;
        if (!(u >= 0.0f) || !(v >= 0.0f) || u > static_cast<float>(columns - 1u) || v > static_cast<float>(rows - 1u))
        {
            return false;
        }

        const uint32_t ci = std::min(static_cast<uint32_t>(std::floor(u)), columns - 2u);
        const uint32_t ri = std::min(static_cast<uint32_t>(std::floor(v)), rows - 2u);
        const float fu = u - static_cast<float>(ci);
        const float fv = v - static_cast<float>(ri);
        const uint32_t base = tile.HeightOffset + ri * columns + ci;
        const float h00 = heights[base];
        const float h10 = heights[base + 1u];
        const float h01 = heights[base + columns];
        const float h11 = heights[base + columns + 1u];
        const bool bMain = ((tile.HeightFirstColumn + ci + tile.HeightFirstRow + ri) & 1u) == 0u;
        if (bMain)
        {
            outHeight = fu >= fv
                ? ((1.0f - fu) * h00 + (fu - fv) * h10) + fv * h11
                : ((1.0f - fv) * h00 + (fv - fu) * h01) + fu * h11;
        }
        else
        {
            outHeight = fu + fv <= 1.0f
                ? (((1.0f - fu) - fv) * h00 + fu * h10) + fv * h01
                : (((fu + fv) - 1.0f) * h11 + (1.0f - fv) * h10) + (1.0f - fu) * h01;
        }
        return true;
    }

    float SampleGrassDrynessLayersReference(const GrassDrynessReferenceLayers& layers,
        const WorldFieldDrynessSampleConstants& constants, float x, float z, bool bFarOnly)
    {
        if (constants.bEnabled == 0)
        {
            return 0.0f;
        }

        const float farU = (x - constants.FarOriginXZ[0]) * constants.FarInvExtent;
        const float farV = (z - constants.FarOriginXZ[1]) * constants.FarInvExtent;
        float farValue = 0.0f;
        if (constants.FarInvExtent > 0.0f && farU >= 0.0f && farV >= 0.0f &&
            farU < 1.0f && farV < 1.0f)
        {
            farValue = SampleDrynessReferenceLayer(layers.FarValues, layers.Resolution, farU, farV);
        }
        if (bFarOnly)
        {
            return farValue;
        }

        const float nearU = (x - constants.NearOriginXZ[0]) * constants.NearInvExtent;
        const float nearV = (z - constants.NearOriginXZ[1]) * constants.NearInvExtent;
        if (constants.NearInvExtent <= 0.0f || nearU < 0.0f || nearV < 0.0f ||
            nearU >= 1.0f || nearV >= 1.0f)
        {
            return farValue;
        }

        const float nearValue = SampleDrynessReferenceLayer(layers.NearValues, layers.Resolution, nearU, nearV);
        const float edgeMeters = std::min(std::min(nearU, 1.0f - nearU), std::min(nearV, 1.0f - nearV)) /
            constants.NearInvExtent;
        const float weight = constants.NearBlendMeters > 0.0f ?
            GrassSaturate(edgeMeters / constants.NearBlendMeters) : 1.0f;
        return GrassLerp(farValue, nearValue, weight);
    }

    GrassGenerateConstants BuildGrassGenerateConstants(const GrassGenerateSettings& settings,
        const Math::Vector3& cameraPos, const Math::Vector4 frustumPlanes[6], uint32_t layerARes,
        uint32_t layerBRes, float chunkSize, const MegaHiZContract* hizOrNull)
    {
        GrassGenerateConstants constants;
        constants.CameraPosition[0] = cameraPos.x;
        constants.CameraPosition[1] = cameraPos.y;
        constants.CameraPosition[2] = cameraPos.z;
        for (uint32_t plane = 0; plane < 6; ++plane)
        {
            constants.FrustumPlanes[plane][0] = frustumPlanes[plane].x;
            constants.FrustumPlanes[plane][1] = frustumPlanes[plane].y;
            constants.FrustumPlanes[plane][2] = frustumPlanes[plane].z;
            constants.FrustumPlanes[plane][3] = frustumPlanes[plane].w;
        }
        uint32_t base = 0;
        uint32_t firstIndex = 0;
        for (uint32_t lod = 0; lod < kGrassLodCount; ++lod)
        {
            constants.BandSpacingMeters[lod] = settings.BandSpacingMeters[lod];
            constants.BandMaxDistanceMeters[lod] = settings.BandMaxDistanceMeters[lod];
            constants.BandMaxDistanceSquared[lod] = settings.BandMaxDistanceMeters[lod] * settings.BandMaxDistanceMeters[lod];
            constants.BandCellsPerAxis[lod] = static_cast<uint32_t>(std::round(settings.TileSizeMeters / settings.BandSpacingMeters[lod]));
            const float spacingRatio = settings.BandSpacingMeters[lod] / settings.BandSpacingMeters[0];
            constants.BandKeepScale[lod] = spacingRatio * spacingRatio;
            constants.LodCapacity[lod] = settings.LodCapacity[lod];
            constants.LodBase[lod] = base;
            constants.LodIndexCount[lod] = settings.LodSegments[lod] * 6u;
            constants.LodFirstIndex[lod] = firstIndex;
            base += settings.LodCapacity[lod];
            firstIndex += constants.LodIndexCount[lod];
        }
        for (uint32_t knot = 0; knot < 4; ++knot)
        {
            constants.KeepDistanceSquared[knot] = settings.KeepDistancesMeters[knot] * settings.KeepDistancesMeters[knot];
            constants.KeepFractions[knot] = settings.KeepFractions[knot];
        }
        for (uint32_t span = 0; span < 3; ++span)
        {
            constants.KeepInvSpanSquared[span] = 1.0f /
                (constants.KeepDistanceSquared[span + 1] - constants.KeepDistanceSquared[span]);
        }
        constants.TileChunkFadeFacing[0] = settings.TileSizeMeters;
        constants.TileChunkFadeFacing[1] = chunkSize;
        constants.TileChunkFadeFacing[2] = settings.FadeStartFraction;
        constants.TileChunkFadeFacing[3] = settings.FacingCullThreshold;
        constants.TilesPerChunk[0] = static_cast<uint32_t>(std::round(chunkSize / settings.TileSizeMeters));
        constants.LayerResolutions[0] = layerARes;
        constants.LayerResolutions[1] = layerBRes;
        constants.SamplingAndFacing[0] = static_cast<float>(layerARes) / chunkSize;
        constants.SamplingAndFacing[1] = settings.BandSpacingMeters[0] * settings.BandSpacingMeters[0];
        constants.SamplingAndFacing[2] = settings.FacingCullThreshold * settings.FacingCullThreshold;
        const float fadeEnd = settings.BandMaxDistanceMeters[2];
        const float fadeStart = settings.FadeStartFraction * fadeEnd;
        constants.SamplingAndFacing[3] = 1.0f / (fadeEnd - fadeStart);
        constants.BladeQuantMaxMeters[0] = settings.HeightQuantMaxMeters;
        constants.BladeQuantMaxMeters[1] = settings.WidthQuantMaxMeters;
        constants.DrynessParams[0] = constants.BandMaxDistanceSquared[0];
        const float drynessDistanceSpan = constants.BandMaxDistanceSquared[1] - constants.BandMaxDistanceSquared[0];
        constants.DrynessParams[1] = drynessDistanceSpan > 0.0f ? 1.0f / drynessDistanceSpan : 0.0f;
        constants.DrynessParams[2] = static_cast<float>(layerBRes) / chunkSize;
        // Dryness は初期値の 0 のまま返し、GPU のフィールドを束縛するときに呼び出し側が設定する。

        float shaderMatrix[16];
        Math::MatrixUtils::TransposeToShaderData(hizOrNull != nullptr ? hizOrNull->ViewProjection :
                                                Math::Matrix4x4::Identity, shaderMatrix);
        for (uint32_t column = 0; column < 4; ++column)
        {
            for (uint32_t row = 0; row < 4; ++row)
            {
                constants.HiZViewProjection[column][row] = shaderMatrix[column * 4 + row];
            }
        }
        if (hizOrNull != nullptr && hizOrNull->bValid && hizOrNull->DepthWidth > 0 && hizOrNull->DepthHeight > 0)
        {
            constants.Flags[0] = kGrassGenerateFlagHiZ;
            // cluster_cull と同じく元の深度寸法を渡す。mip0 はその半分（切り上げ）。
            constants.HiZDimensions[0] = hizOrNull->DepthWidth;
            constants.HiZDimensions[1] = hizOrNull->DepthHeight;
            constants.HiZDimensions[2] = HiZPyramid::ComputeMipCount(
                HiZPyramid::ComputeBaseSize(hizOrNull->DepthWidth),
                HiZPyramid::ComputeBaseSize(hizOrNull->DepthHeight));
        }
        return constants;
    }

    void SetGrassViewClearance(GrassGenerateConstants& constants, const ViewClearanceParameters& parameters)
    {
        constants.ViewClearance = MakeViewClearanceGpuData(parameters, parameters.bAffectGrass);
    }

    GrassGenerateCounts RunGrassGenerateReference(const GrassFieldRenderData& field,
        const GrassGenerateConstants& constants, const GrassTileInfo* tiles, uint32_t tileCount,
        Container::VariableArray<GrassBladeRecord>* outRecords, const GrassDrynessReferenceLayers* drynessLayers,
        const float* tileHeights, size_t tileHeightCount)
    {
        assert((constants.Flags[0] & kGrassGenerateFlagHiZ) == 0);
        GrassGenerateCounts counts;
        if (tiles == nullptr || field.LayerAResolution == 0 || field.Species.empty())
        {
            return counts;
        }
        const float chunkSize = constants.TileChunkFadeFacing[1];
        const uint32_t resolution = constants.LayerResolutions[0];
        assert(resolution == field.LayerAResolution && constants.LayerResolutions[1] == field.LayerBResolution &&
               chunkSize == field.ChunkSizeMeters);
        const uint32_t layerBResolution = field.LayerBResolution;
        const float invPixelWidth = constants.SamplingAndFacing[0];
        const float baseCellArea = constants.SamplingAndFacing[1];

        for (uint32_t tileIndex = 0; tileIndex < tileCount; ++tileIndex)
        {
            const GrassTileInfo& tile = tiles[tileIndex];
            const uint32_t band = tile.Band;
            if (band >= kGrassLodCount)
            {
                continue;
            }
            const float spacing = constants.BandSpacingMeters[band];
            const uint32_t n = constants.BandCellsPerAxis[band];
            counts.Candidates += static_cast<uint64_t>(n) * n;
            const bool bUseHeightField = (tile.Flags & kGrassTileFlagHeightField) != 0u;
            if (bUseHeightField)
            {
                const uint32_t columns = tile.HeightSize & 0xFFFFu;
                const uint32_t rows = tile.HeightSize >> 16u;
                const size_t heightOffset = tile.HeightOffset;
                const size_t heightCount = static_cast<size_t>(columns) * rows;
                if (tileHeights == nullptr || columns < 2u || rows < 2u ||
                    columns > kGrassMaxTileHeightAxis || rows > kGrassMaxTileHeightAxis ||
                    heightOffset > tileHeightCount || heightCount > tileHeightCount - heightOffset)
                {
                    continue;
                }
            }
            const int32_t cx = GrassFloorDiv(tile.TileX, constants.TilesPerChunk[0]);
            const int32_t cz = GrassFloorDiv(tile.TileZ, constants.TilesPerChunk[0]);
            const GrassFieldChunkRenderData* pChunk = FindChunk(field, cx, cz);
            if (pChunk == nullptr)
            {
                continue;
            }
            const uint64_t pixelEnd = static_cast<uint64_t>(pChunk->LayerAByteOffset) +
                static_cast<uint64_t>(resolution) * resolution * 4;
            if (pixelEnd > field.LayerAPixels.size())
            {
                continue;
            }
            const uint8_t* pixels = field.LayerAPixels.data() + pChunk->LayerAByteOffset;
            const uint64_t layerBPixelEnd = static_cast<uint64_t>(pChunk->LayerBByteOffset) +
                static_cast<uint64_t>(layerBResolution) * layerBResolution * 4;
            const uint8_t* layerBPixels = layerBResolution != 0 && layerBPixelEnd <= field.LayerBPixels.size() ?
                field.LayerBPixels.data() + pChunk->LayerBByteOffset : nullptr;
            const float chunkOriginX = static_cast<float>(cx) * chunkSize;
            const float chunkOriginZ = static_cast<float>(cz) * chunkSize;
            for (uint32_t j = 0; j < n; ++j)
            {
                for (uint32_t i = 0; i < n; ++i)
                {
                    // uint の乗算で負の座標も 2 の補数のまま写し、符号付きの桁あふれを避ける。
                    const uint32_t gx = static_cast<uint32_t>(tile.TileX) * n + i;
                    const uint32_t gz = static_cast<uint32_t>(tile.TileZ) * n + j;
                    const uint32_t saltBase = band * 8u;
                    const float jx = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltJitterX));
                    const float jz = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltJitterZ));
                    const float x = tile.OriginX + (static_cast<float>(i) + jx) * spacing;
                    const float z = tile.OriginZ + (static_cast<float>(j) + jz) * spacing;
                    float y = tile.GroundY;
                    if (bUseHeightField && !SampleGrassTileHeight(constants, tile, tileHeights, x, z, y))
                    {
                        continue;
                    }

                    // 手順 2。シェーダーは precise を付け、積和を融合させず左から足す。
                    const float dx = x - constants.CameraPosition[0];
                    const float dy = y - constants.CameraPosition[1];
                    const float dz = z - constants.CameraPosition[2];
                    const float distanceSquared = (dx * dx + dy * dy) + dz * dz;
                    if (distanceSquared > constants.BandMaxDistanceSquared[2])
                    {
                        continue;
                    }
                    const float keep = ComputeKeepFraction(distanceSquared, constants);
                    const float scaledKeep = keep * constants.BandKeepScale[band];
                    const float keepBand = scaledKeep < 1.0f ? scaledKeep : 1.0f;

                    float red;
                    float green;
                    uint32_t speciesId;
                    // GLSL へ写すため差と積も float で行う。画素の中心と番地は GrassField と同じ。
                    const float localX = x - chunkOriginX;
                    const float localZ = z - chunkOriginZ;
                    SampleLayerA(pixels, resolution, invPixelWidth, localX, localZ, red, green, speciesId);
                    if (speciesId >= field.Species.size())
                    {
                        speciesId = 0;
                    }
                    const GrassSpeciesGpuData& species = field.Species[speciesId];
                    const float baseDryness = SampleLayerB(layerBPixels, layerBResolution, constants.DrynessParams[2],
                                                           localX, localZ);
                    const float fieldDryness = drynessLayers != nullptr && constants.Dryness.bEnabled != 0 ?
                        SampleGrassDrynessLayersReference(*drynessLayers, constants.Dryness, x, z, band == 2u) : 0.0f;
                    const float dryness = GrassEffectiveDryness(fieldDryness, baseDryness);
                    const float farWeight = GrassDrynessFarWeight(distanceSquared, constants);
                    const float speciesDensity = species.BladesPerSquareMeter * baseCellArea;
                    const float densityScale = speciesDensity < 1.0f ? speciesDensity : 1.0f;
                    float density = (red * kGrassInv255) * densityScale;
                    const float heightScale = green * kGrassInv255;
                    const float hash2 = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltKeep));
                    float colorAmount = 0.0f;
                    if (dryness > 0.0f)
                    {
                        density *= GrassLerp(1.0f, species.DrynessScales[0], dryness);
                        colorAmount = dryness * GrassLerp(species.DryColor[3], species.DrynessScales[3], farWeight);
                    }
                    // 手順 4。厳密な > の比較を保つ。シェーダーは precise を付ける。
                    const float keepProbability = density * keepBand;
                    if (!(keepProbability > hash2))
                    {
                        continue;
                    }

                    const float heightRandom = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltHeight));
                    float height = Lerp(species.HeightMinMeters, species.HeightMaxMeters, heightRandom) * heightScale;
                    if (dryness > 0.0f)
                    {
                        height *= GrassLerp(1.0f, species.DrynessScales[1], dryness) *
                            (1.0f - (species.DrynessFar[0] * farWeight) * dryness);
                    }
                    if (height <= 0.0f)
                    {
                        continue;
                    }
                    // 手順 6。シェーダーは precise を付け、dot に置き換えず同じ順で評価する。
                    const float halfHeight = height * 0.5f;
                    const float centerY = y + halfHeight;
                    const Math::Vector3 clearancePoint(x, centerY, z);
                    if (ViewClearanceIsActive(constants.ViewClearance))
                    {
                        const float c0 = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltClearance0));
                        const float c1 = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltClearance1));
                        const float c2 = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltClearance2));
                        const float u = std::max(std::min(c0, c1), std::min(std::max(c0, c1), c2));
                        const float g = GrassHashToUnit(GrassHash(gz, gx, saltBase + kGrassHashSaltClearance0));
                        if (!ViewClearanceKeep(constants.ViewClearance, clearancePoint, u, g))
                        {
                            continue;
                        }
                    }
                    const float radius = halfHeight + constants.BladeQuantMaxMeters[1];
                    bool bOutside = false;
                    for (uint32_t plane = 0; plane < 6; ++plane)
                    {
                        const float* p = constants.FrustumPlanes[plane];
                        const float planeDistance = ((p[0] * x + p[1] * centerY) + p[2] * z) + p[3];
                        if (planeDistance < -radius)
                        {
                            bOutside = true;
                            break;
                        }
                    }
                    if (bOutside)
                    {
                        continue;
                    }

                    const float tx = -dx;
                    const float tz = -dz;
                    const float horizontalDistanceSquared = tx * tx + tz * tz;
                    if (horizontalDistanceSquared >= 1.0e-8f)
                    {
                        const float facingRandom = GrassHashToUnit(GrassHash(gx, gz, saltBase + kGrassHashSaltFacing));
                        const float u = 2.0f * facingRandom - 1.0f;
                        const float uSquared = u * u;
                        const float normalX = 1.0f - uSquared;
                        const float normalZ = 2.0f * u;
                        const float a = normalX * tx + normalZ * tz;
                        const float normalLength = 1.0f + uSquared;
                        const float normalLengthSquared = normalLength * normalLength;
                        const float facingLimit = (constants.SamplingAndFacing[2] * normalLengthSquared) *
                            horizontalDistanceSquared;
                        // 手順 7。正規化せず二乗で比べる。シェーダーは precise を付ける。
                        if (a * a < facingLimit)
                        {
                            continue;
                        }
                    }

                    // HZB の判定は GPU だけ。カウンタは記録の容量に達しても増やす。
                    const uint32_t recordIndex = counts.PerLod[band]++;
                    if (outRecords != nullptr && recordIndex < constants.LodCapacity[band])
                    {
                        // 判定をすべて終えてから記録の値を作る。近似の誤差をカウンタへ戻さない。
                        const float safeKeep = keep > 1.0e-6f ? keep : 1.0e-6f;
                        const float width = species.BladeWidthMeters * (1.0f / std::sqrt(safeKeep));
                        const float fade = ComputeFade(std::sqrt(distanceSquared), constants);
                        GrassBladeRecord record;
                        record.PositionX = x;
                        record.PositionY = y;
                        record.PositionZ = z;
                        float recordHeight = height;
                        if (ViewClearanceIsActive(constants.ViewClearance))
                        {
                            const float visibility = ViewClearanceVisibility(constants.ViewClearance, clearancePoint);
                            recordHeight = height * Lerp(constants.ViewClearance.Shape[3], 1.0f, visibility);
                        }
                        record.Packed = PackGrassBlade(recordHeight, width, speciesId, fade,
                            constants.BladeQuantMaxMeters[0], constants.BladeQuantMaxMeters[1]);
                        record.DrynessPacked = dryness > 0.0f ? PackGrassDryness(dryness, colorAmount) : 0u;
                        outRecords->push_back(record);
                    }
                }
            }
        }
        return counts;
    }
} // namespace NorvesLib::Core::Rendering

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif

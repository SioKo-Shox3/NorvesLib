#include "Rendering/GrassPathTracingCards.h"

#include "Rendering/AcesOutputLut.h"
#include "Rendering/GrassBladeMesh.h"
#include "Rendering/GrassGenerateReference.h"
#include "Rendering/GrassTileSelector.h"
#include "Vegetation/GrassSpecies.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr uint32_t kCellWidth = 16;
        constexpr uint32_t kCellHeight = 32;
        constexpr uint32_t kColorSteps = 4;
        constexpr uint32_t kDrySteps = 4;
        constexpr uint32_t kAtlasWidth = kCellWidth * kColorSteps * kDrySteps;

        struct AtlasCell
        {
            uint32_t X;
            uint32_t Y;
            float Left;
            float Right;
            float Root;
            float Tip;
        };

        AtlasCell GetAtlasCell(uint32_t speciesId, uint32_t colorStep, uint32_t dryStep, uint32_t atlasHeight)
        {
            const uint32_t x = (dryStep * kColorSteps + colorStep) * kCellWidth;
            const uint32_t y = speciesId * kCellHeight;
            // 繰り返しと線形補間で隣のセルが混ざらないように、両端の画素の中心を使う。
            const float height = static_cast<float>(atlasHeight);
            return {x, y, (x + 0.5f) / kAtlasWidth, (x + kCellWidth - 0.5f) / kAtlasWidth,
                    (y + 0.5f) / height, (y + kCellHeight - 0.5f) / height};
        }

        AtlasCell GetBladeCell(const GrassBladeRecord& blade, uint32_t lod, float spacing,
            uint32_t speciesId, uint32_t atlasHeight)
        {
            const uint32_t gx = static_cast<uint32_t>(static_cast<int32_t>(std::floor(blade.PositionX / spacing)));
            const uint32_t gz = static_cast<uint32_t>(static_cast<int32_t>(std::floor(blade.PositionZ / spacing)));
            // 色倍率 0.85〜1.15 の等間隔の段を、倍率に変換する前の乱数で選ぶ。
            const float variation = GrassHashToUnit(GrassHash(gx, gz, lod * 8u + kGrassHashSaltColor));
            float dryness = 0.0f;
            float colorAmount = 0.0f;
            UnpackGrassDryness(blade.DrynessPacked, dryness, colorAmount);
            const uint32_t colorStep = static_cast<uint32_t>(std::round(variation * (kColorSteps - 1)));
            const uint32_t dryStep = static_cast<uint32_t>(std::round(colorAmount * (kDrySteps - 1)));
            return GetAtlasCell(speciesId, colorStep, dryStep, atlasHeight);
        }

        void WriteAtlasCell(const GrassSpeciesGpuData& data, const AtlasCell& cell, float variation,
            float amount, uint8_t roughness, GrassPathTracingAtlas& out)
        {
            // 同じ行では色が共通で、葉の輪郭を表すアルファだけが横位置で変わる。
            for (uint32_t y = 0; y < kCellHeight; ++y)
            {
                const float v = static_cast<float>(y) / (kCellHeight - 1);
                uint8_t rgb[3]{};
                for (uint32_t c = 0; c < 3; ++c)
                {
                    const float base = GrassLerp(data.RootColor[c], data.TipColor[c], v) * variation;
                    const float linear = amount > 0.0f ? GrassLerp(base, data.DryColor[c] * variation, amount) : base;
                    rgb[c] = static_cast<uint8_t>(std::lround(EncodeSrgb(linear) * 255.0));
                }
                for (uint32_t x = 0; x < kCellWidth; ++x)
                {
                    const float u = static_cast<float>(x) / (kCellWidth - 1);
                    const size_t pixel = ((cell.Y + y) * out.Width + cell.X + x) * 4;
                    for (uint32_t c = 0; c < 3; ++c)
                    {
                        out.AlbedoPixels[pixel + c] = rgb[c];
                        out.RoughnessPixels[pixel + c] = roughness;
                    }
                    out.AlbedoPixels[pixel + 3] = std::abs(2.0f * u - 1.0f) <= 1.0f - 0.9f * v ? 255 : 0;
                    out.RoughnessPixels[pixel + 3] = 255;
                }
            }
        }

        bool IsFinitePosition(const Math::Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        GrassDrawConstants MakeDrawConstants(const GrassPathTracingCardInput& input,
            const GrassGenerateSettings& settings)
        {
            GrassDrawConstants draw{};
            draw.CameraPosition[0] = input.CameraPosition.x;
            draw.CameraPosition[1] = input.CameraPosition.y;
            draw.CameraPosition[2] = input.CameraPosition.z;
            draw.Surface[0] = 0.0f;
            // 最小画素幅が正のときだけ拡幅するので、0 で根元の物理幅を保つ。
            draw.Surface[1] = 0.0f;
            // 近接時の縮みは GrassPass と同じく GrassDrawConstants の既定値を使う。
            for (uint32_t lod = 0; lod < kGrassLodCount; ++lod)
            {
                draw.BandSpacingMeters[lod] = settings.BandSpacingMeters[lod];
                draw.LodSegments[lod] = settings.LodSegments[lod];
            }
            draw.Quant[0] = settings.HeightQuantMaxMeters;
            draw.Quant[1] = settings.WidthQuantMaxMeters;
            if (input.Wind.bEnabled)
            {
                const WindParameters wind = SanitizeWindParameters(input.Wind);
                draw.Flags[0] |= kGrassDrawFlagWind;
                WindDirectionXZ(wind, draw.Wind[0], draw.Wind[1]);
                draw.Wind[2] = WindClockSeconds(input.GameTotalTime);
                draw.Wind[3] = draw.Wind[2];
                draw.WindParams[0] = wind.BaseSpeed;
                draw.WindParams[1] = wind.GustStrength;
                draw.WindParams[2] = wind.GustFrequencyHz;
                draw.WindParams[3] = wind.GustScaleMeters;
                draw.WindExtra[0] = wind.Turbulence;
            }
            return draw;
        }

        struct RankedBlade
        {
            float DistanceSquared;
            uint32_t RecordIndex;
            uint32_t Lod;
        };

        uint32_t GenerateBlades(const GrassPathTracingCardInput& input, const GrassGenerateSettings& settings,
            float radius, Container::VariableArray<GrassBladeRecord>& records, Container::VariableArray<RankedBlade>& ranked)
        {
            const GrassFieldRenderData& field = *input.Field;
            const Math::Vector3& camera = input.CameraPosition;
            GrassTileSelectionInput selection{};
            selection.CameraPosition = camera;
            // WindowSize は層番号を割り当てる窓の一辺（チャンク数）。探索範囲は最遠の帯で決まる。
            const float range = std::min(radius, settings.BandMaxDistanceMeters[kGrassLodCount - 1]);
            // 半径の両端がチャンク境界に重なる場合は、外側で接するチャンクも含む。
            selection.WindowSize = 2u * static_cast<uint32_t>(std::ceil(range / field.ChunkSizeMeters)) + 2u;
            Math::Vector4 planes[6]{};
            for (uint32_t i = 0; i < 6; ++i)
            {
                planes[i].w = 1.0e6f;
                selection.FrustumPlanes[i][3] = planes[i].w;
            }

            GrassTileSelector selector;
            Container::VariableArray<GrassTileInfo> tiles;
            selector.Select(field, settings, selection, tiles);
            const float radiusSquared = radius * radius;
            Container::VariableArray<GrassTileInfo> bands[kGrassLodCount];
            for (const GrassTileInfo& tile : tiles)
            {
                const float dx = camera.x - std::clamp(camera.x, tile.OriginX, tile.OriginX + settings.TileSizeMeters);
                const float dz = camera.z - std::clamp(camera.z, tile.OriginZ, tile.OriginZ + settings.TileSizeMeters);
                if (dx * dx + dz * dz <= radiusSquared)
                {
                    bands[tile.Band].push_back(tile);
                }
            }

            const auto* heightField = GetGrassGroundHeightField(field.GroundHeightField.get(), settings);
            Container::VariableArray<float> heights;
            if (heightField)
            {
                for (auto& band : bands)
                {
                    if (!band.empty())
                    {
                        AppendGrassTileHeights(*heightField, band.data(), static_cast<uint32_t>(band.size()), heights);
                    }
                }
            }
            GrassGenerateConstants constants = BuildGrassGenerateConstants(settings, camera, planes,
                field.LayerAResolution, field.LayerBResolution, field.ChunkSizeMeters);
            SetGrassHeightGrid(constants, heightField);
            SetGrassViewClearance(constants, input.ViewClearance);

            // 記録には帯番号がないので、帯ごとに追記した範囲に LOD を対応づける。
            uint32_t overflow = 0;
            for (uint32_t lod = 0; lod < kGrassLodCount; ++lod)
            {
                const auto& band = bands[lod];
                if (band.empty())
                {
                    continue;
                }
                const uint32_t first = static_cast<uint32_t>(records.size());
                const GrassGenerateCounts counts = RunGrassGenerateReference(field, constants,
                    band.data(), static_cast<uint32_t>(band.size()), &records, nullptr, heights.data(), heights.size());
                const uint32_t end = static_cast<uint32_t>(records.size());
                overflow += counts.PerLod[lod] - (end - first);
                for (uint32_t index = first; index < end; ++index)
                {
                    const GrassBladeRecord& blade = records[index];
                    const Math::Vector3 root(blade.PositionX, blade.PositionY, blade.PositionZ);
                    const float distanceSquared = (root - camera).LengthSquared();
                    if (std::isfinite(distanceSquared) && distanceSquared <= radiusSquared)
                    {
                        ranked.push_back({distanceSquared, index, lod});
                    }
                }
            }
            return overflow;
        }

        struct CardGeometry
        {
            Math::Vector3 RootLeft;
            Math::Vector3 RootRight;
            Math::Vector3 TipLeft;
            Math::Vector3 TipRight;
            Math::Vector3 Normal;
        };

        bool MakeCardGeometry(const GrassDrawConstants& draw, const GrassSpeciesGpuData& species,
            const GrassBladeRecord& blade, uint32_t lod, const Math::Vector3& camera, CardGeometry& card)
        {
            const uint32_t bottom = lod << 16;
            const uint32_t top = bottom | (draw.LodSegments[lod] << 1);
            card.RootLeft = EvaluateGrassBladeVertex(draw, species, blade, lod, bottom, false);
            card.RootRight = EvaluateGrassBladeVertex(draw, species, blade, lod, bottom | 1u, false);
            const Math::Vector3 topLeft = EvaluateGrassBladeVertex(draw, species, blade, lod, top, false);
            const Math::Vector3 topRight = EvaluateGrassBladeVertex(draw, species, blade, lod, top | 1u, false);
            const Math::Vector3 root = (card.RootLeft + card.RootRight) * 0.5f;
            const Math::Vector3 tip = (topLeft + topRight) * 0.5f;
            const Math::Vector3 width = card.RootRight - card.RootLeft;
            if (!IsFinitePosition(root) || !IsFinitePosition(tip) || !IsFinitePosition(width))
            {
                return false;
            }

            // 板は根元の幅のままにし、葉の先細りは画像のアルファで表す。
            card.TipLeft = tip - width * 0.5f;
            card.TipRight = tip + width * 0.5f;
            Math::Vector3 normal = Math::Vector3::Cross(tip - root, width);
            const float areaSquared = normal.LengthSquared();
            if (!std::isfinite(areaSquared) || areaSquared <= 1.0e-12f)
            {
                return false;
            }
            normal /= std::sqrt(areaSquared);
            if (Math::Vector3::Dot(normal, camera - root) < 0.0f)
            {
                normal *= -1.0f;
            }
            card.Normal = (normal * 0.65f + Math::Vector3(0.0f, 0.35f, 0.0f)).Normalized();
            return true;
        }

        void AppendCard(const CardGeometry& card, const AtlasCell& cell, GrassPathTracingCards& out)
        {
            const uint32_t first = static_cast<uint32_t>(out.Vertices.size());
            const auto appendVertex = [&](const Math::Vector3& p, float u, float v)
            {
                const Math::Vector3& n = card.Normal;
                out.Vertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z}, {u, v}});
            };
            appendVertex(card.RootLeft, cell.Left, cell.Root);
            appendVertex(card.RootRight, cell.Right, cell.Root);
            appendVertex(card.TipLeft, cell.Left, cell.Tip);
            appendVertex(card.TipRight, cell.Right, cell.Tip);
            out.Indices.insert(out.Indices.end(), {first, first + 1, first + 2, first + 1, first + 3, first + 2});
            ++out.BladeCount;
        }
    } // namespace

    bool BuildGrassPathTracingCards(const GrassPathTracingCardInput& input,
        const GrassPathTracingCardSettings& settings, GrassPathTracingCards& out)
    {
        out = {};
        GrassGenerateSettings generate{};
        generate.FacingCullThreshold = 0.0f;
        if (!input.Field || input.Field->Species.empty() || input.Field->Species.size() > Vegetation::GrassSpeciesMaxCount ||
            input.Field->LayerAResolution == 0 || input.Field->LayerBResolution == 0 ||
            !IsFinitePosition(input.CameraPosition) || !std::isfinite(settings.RadiusMeters) ||
            settings.RadiusMeters <= 0.0f || settings.MaxTriangles < 2 ||
            (input.Wind.bEnabled && !std::isfinite(input.GameTotalTime)))
        {
            return false;
        }
        const GrassFieldRenderData& field = *input.Field;
        const double tilesPerChunk = static_cast<double>(field.ChunkSizeMeters) / generate.TileSizeMeters;
        if (!std::isfinite(tilesPerChunk) || tilesPerChunk < 1.0 || tilesPerChunk > INT32_MAX ||
            tilesPerChunk != std::floor(tilesPerChunk))
        {
            return false;
        }
        if (field.Chunks.empty())
        {
            return true;
        }
        // 選別と頂点評価でタイルとセルの座標を int32_t に変換する。
        const double cellLimit = static_cast<double>(INT32_MAX) * generate.BandSpacingMeters[0];
        const double extent = generate.BandMaxDistanceMeters[kGrassLodCount - 1] + generate.TileSizeMeters;
        if (std::abs(input.CameraPosition.x) + extent > cellLimit ||
            std::abs(input.CameraPosition.z) + extent > cellLimit)
        {
            return false;
        }

        Container::VariableArray<GrassBladeRecord> records;
        Container::VariableArray<RankedBlade> ranked;
        out.OverflowBladeCount = GenerateBlades(input, generate, settings.RadiusMeters, records, ranked);
        // 添字は帯、タイル、セルの順に一意に決まる。同じ二乗距離でも比較結果が同順位にならない。
        std::sort(ranked.begin(), ranked.end(), [](const RankedBlade& a, const RankedBlade& b)
        {
            return a.DistanceSquared != b.DistanceSquared ? a.DistanceSquared < b.DistanceSquared :
                a.RecordIndex < b.RecordIndex;
        });

        const GrassDrawConstants draw = MakeDrawConstants(input, generate);
        const uint32_t atlasHeight = static_cast<uint32_t>(field.Species.size()) * kCellHeight;
        const uint32_t maxBlades = settings.MaxTriangles / 2;
        const size_t capacity = std::min<size_t>(maxBlades, ranked.size());
        out.Vertices.reserve(capacity * 4);
        out.Indices.reserve(capacity * 6);
        for (const RankedBlade& entry : ranked)
        {
            const GrassBladeRecord& blade = records[entry.RecordIndex];
            const uint32_t speciesId = UnpackGrassBlade(blade.Packed, draw.Quant[0], draw.Quant[1]).SpeciesId;
            CardGeometry card;
            if (!MakeCardGeometry(draw, field.Species[speciesId], blade, entry.Lod, input.CameraPosition, card))
            {
                continue;
            }
            // 面積のない株は上限で落とした株にも含めない。
            if (out.BladeCount >= maxBlades)
            {
                ++out.DroppedBladeCount;
                continue;
            }
            const AtlasCell cell = GetBladeCell(blade, entry.Lod, draw.BandSpacingMeters[entry.Lod], speciesId, atlasHeight);
            AppendCard(card, cell, out);
        }
        return true;
    }

    bool BuildGrassPathTracingAtlas(const Container::VariableArray<GrassSpeciesGpuData>& species,
        GrassPathTracingAtlas& out)
    {
        out = {};
        if (species.empty() || species.size() > Vegetation::GrassSpeciesMaxCount)
        {
            return false;
        }
        out.Width = kAtlasWidth;
        out.Height = static_cast<uint32_t>(species.size()) * kCellHeight;
        const size_t byteCount = static_cast<size_t>(out.Width) * out.Height * 4;
        out.AlbedoPixels.resize(byteCount);
        out.RoughnessPixels.resize(byteCount);

        for (uint32_t id = 0; id < species.size(); ++id)
        {
            const GrassSpeciesGpuData& data = species[id];
            const uint8_t roughness = static_cast<uint8_t>(std::lround(GrassSaturate(data.Roughness) * 255.0f));
            for (uint32_t dry = 0; dry < kDrySteps; ++dry)
            {
                const float amount = static_cast<float>(dry) / (kDrySteps - 1);
                for (uint32_t color = 0; color < kColorSteps; ++color)
                {
                    const AtlasCell cell = GetAtlasCell(id, color, dry, out.Height);
                    const float variation = 0.85f + 0.3f * static_cast<float>(color) / (kColorSteps - 1);
                    WriteAtlasCell(data, cell, variation, amount, roughness, out);
                }
            }
        }
        return true;
    }
} // namespace NorvesLib::Core::Rendering

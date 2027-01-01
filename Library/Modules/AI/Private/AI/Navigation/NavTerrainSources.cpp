// 実行時と cook 時の地形・草をナビの焼きが使う単位で読み出す。
#include "AI/Navigation/NavTerrainSources.h"

#include "Asset/CookedTerrainFormat.h"
#include "Asset/CookedTextureFormat.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Vegetation/GrassField.h"

#include <algorithm>
#include <cmath>
#include <new>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace NorvesLib::Modules::AI
{
    namespace Asset = Core::Asset;
    namespace Terrain = Core::Rendering::Terrain;

    namespace
    {
        constexpr float kDegreesPerRadian = 180.0f / std::numbers::pi_v<float>;

        uint8_t SampleGrass(const Core::Vegetation::GrassField* grass, const NavGrassCostSettings& settings,
                            float x, float z)
        {
            if (!grass)
            {
                return 0;
            }
            const auto sample = grass->Sample(x, z);
            return sample.bValid ? ComputeNavGrassQ(sample.Density, sample.HeightMeters, settings) : 0;
        }

        // ナビで使わない層の展開や形式の検査を避けるため、高さ場には HGT0 だけを渡す。
        Asset::CookedTerrainData MakeHeightOnlyTerrain(const Asset::CookedTerrainData& terrain)
        {
            Asset::CookedTerrainData heightOnly = terrain;
            heightOnly.Layers.clear();
            heightOnly.LayerRanges.clear();
            const int32_t layerIndex = terrain.FindLayer(Asset::CookedTerrainFormatV0::HeightLayerFourCC);
            if (layerIndex < 0)
            {
                return heightOnly;
            }

            const uint32_t heightLayer = static_cast<uint32_t>(layerIndex);
            heightOnly.Layers.push_back(terrain.Layers[heightLayer]);
            for (size_t i = 0; i < terrain.Tiles.size(); ++i)
            {
                const auto* range = terrain.GetLayerRange(static_cast<uint32_t>(i), heightLayer);
                heightOnly.LayerRanges.push_back(range ? *range : Asset::CookedTerrainLayerRange{});
            }
            return heightOnly;
        }

        // 高さ場の生成で寸法とタイル座標を検証した後、同じ標本配置に水深を展開する。
        bool ReadWaterLayer(const Asset::CookedTerrainData& terrain, Core::Container::VariableArray<float>& depths,
                            Core::Container::AnsiString& outError)
        {
            const int32_t layerIndex = terrain.FindLayer(kNavWaterDepthLayerFourCC);
            if (layerIndex < 0)
            {
                return true;
            }
            const auto& layer = terrain.Layers[layerIndex];
            const bool isR16 = layer.PixelFormat == Asset::CookedTexturePixelFormat::R16UNorm;
            if (layer.Encoding != Asset::CookedTerrainFormatV0::LayerEncodingEmbeddedNvtex ||
                (!isR16 && layer.PixelFormat != Asset::CookedTexturePixelFormat::R8UNorm) ||
                layer.ColorSpace != Asset::CookedTextureColorSpace::Linear || layer.Semantic != kNavWaterDepthLayerSemantic)
            {
                outError = "NVTRN の WDP0 の格納方法・画素形式・色空間・意味の文字列が規定と異なります";
                return false;
            }

            const size_t columns = static_cast<size_t>(terrain.CellCountX) + 1;
            const size_t rows = static_cast<size_t>(terrain.CellCountZ) + 1;
            const size_t side = terrain.GetSamplesPerSide();
            const uint32_t waterIndex = static_cast<uint32_t>(layerIndex);
            Core::Container::VariableArray<uint16_t> samples16;
            const float maxSample = isR16 ? 65535.0f : 255.0f;
            // 有効な水深は非負なので、未記入の標本だけを負値で表す。タイルの格納順は任意。
            depths.assign(columns * rows, -1.0f);
            for (size_t i = 0; i < terrain.Tiles.size(); ++i)
            {
                const uint32_t tileIndex = static_cast<uint32_t>(i);
                Asset::CookedTextureParseResult parsed8;
                Core::Container::Span<const uint8_t> samples8;
                bool valid = false;
                if (isR16)
                {
                    valid = terrain.ReadLayerR16(tileIndex, waterIndex, samples16);
                }
                else
                {
                    parsed8 = Asset::ParseCookedTexture(terrain.GetLayerBlob(tileIndex, waterIndex));
                    const auto& texture = parsed8.Texture;
                    valid = parsed8.Succeeded() && texture.LayerCount == 1 && texture.Width == side && texture.Height == side &&
                            texture.PixelFormat == layer.PixelFormat && texture.ColorSpace == layer.ColorSpace;
                    samples8 = texture.GetMipBytes(0);
                }
                if (!valid)
                {
                    outError = "NVTRN の WDP0 に有効な単層 NVTEX がないか、寸法・画素形式・色空間が層の規定と異なります";
                    return false;
                }
                if ((isR16 ? samples16.size() : samples8.size()) != side * side)
                {
                    outError = "NVTRN の WDP0 の mip0 のバイト数が標本数と一致しません";
                    return false;
                }
                const auto& tile = terrain.Tiles[i];
                const size_t firstColumn = static_cast<size_t>(tile.TileX) * terrain.TileCells;
                const size_t firstRow = static_cast<size_t>(tile.TileZ) * terrain.TileCells;
                for (size_t z = 0; z < side; ++z)
                {
                    for (size_t x = 0; x < side; ++x)
                    {
                        const size_t index = z * side + x;
                        const uint32_t value = isR16 ? samples16[index] : samples8[index];
                        const float meters = static_cast<float>(value) / maxSample * kNavWaterDepthLayerMaxMeters;
                        float& depth = depths[(firstRow + z) * columns + firstColumn + x];
                        if (depth >= 0.0f && depth != meters)
                        {
                            outError = "NVTRN の隣接タイルの共有辺で WDP0 の水深が一致しません";
                            return false;
                        }
                        depth = meters;
                    }
                }
            }
            return true;
        }
    }

    uint8_t ComputeNavGrassQ(float density, float heightMeters, const NavGrassCostSettings& settings)
    {
        const float reference = settings.ReferenceHeightMeters;
        if (!std::isfinite(density) || !std::isfinite(heightMeters) || !std::isfinite(reference) || reference <= 0.0f)
        {
            return 0;
        }
        const double heightRatio = std::clamp(static_cast<double>(heightMeters) / reference, 0.0, 1.0);
        return static_cast<uint8_t>(std::round(255.0 * std::clamp(density, 0.0f, 1.0f) * heightRatio));
    }

    EngineNavTerrainSource::EngineNavTerrainSource(const Terrain::TerrainSystem* terrain,
                                                   const Core::Vegetation::GrassField* grass,
                                                   const NavGrassCostSettings& settings)
        : m_pTerrain(terrain), m_pGrass(grass), m_GrassSettings(settings)
    {
    }

    float EngineNavTerrainSource::SampleHeight(float x, float z) const
    {
        Terrain::GroundSample sample;
        return m_pTerrain && m_pTerrain->SampleGround(x, z, sample) ? sample.Height : Terrain::kOutOfRangeHeight;
    }

    bool EngineNavTerrainSource::SampleSurfaceSlopeDegrees(float x, float z, float& outDegrees) const
    {
        Terrain::GroundSample sample;
        if (!m_pTerrain || !m_pTerrain->SampleGround(x, z, sample) || !std::isfinite(sample.SlopeRadians))
        {
            return false;
        }
        outDegrees = sample.SlopeRadians * kDegreesPerRadian;
        return true;
    }

    float EngineNavTerrainSource::SampleWaterDepth(float, float) const
    {
        return 0.0f;
    }

    uint8_t EngineNavTerrainSource::SampleGrassDensity(float x, float z) const
    {
        return SampleGrass(m_pGrass, m_GrassSettings, x, z);
    }

    bool CookedTerrainNavSource::Initialize(const Asset::CookedTerrainData& terrain, const Core::Vegetation::GrassField* grass,
                                           const NavGrassCostSettings& settings, Core::Container::AnsiString& outError)
    {
        Core::Container::TSharedPtr<const Terrain::TerrainHeightField> heightField;
        try
        {
            heightField = Terrain::TerrainHeightField::CreateFromCookedTerrain(MakeHeightOnlyTerrain(terrain), outError);
        }
        catch (const std::bad_alloc&)
        {
            outError = "NVTRN の HGT0 を取り出すメモリを確保できません";
            return false;
        }
        catch (const std::length_error&)
        {
            outError = "NVTRN の HGT0 を取り出すための配列が格納上限を超えています";
            return false;
        }
        if (!heightField)
        {
            return false;
        }
        Core::Container::VariableArray<float> depths;
        try
        {
            if (!ReadWaterLayer(terrain, depths, outError))
            {
                return false;
            }
        }
        catch (const std::bad_alloc&)
        {
            outError = "NVTRN の WDP0 を展開するメモリを確保できません";
            return false;
        }
        catch (const std::length_error&)
        {
            outError = "NVTRN の WDP0 の格子が配列の格納上限を超えています";
            return false;
        }

        m_HeightField = std::move(heightField);
        m_WaterDepths = std::move(depths);
        m_pGrass = grass;
        m_GrassSettings = settings;
        return true;
    }

    float CookedTerrainNavSource::SampleHeight(float x, float z) const
    {
        return m_HeightField ? m_HeightField->SampleHeight(x, z) : Terrain::kOutOfRangeHeight;
    }

    bool CookedTerrainNavSource::SampleSurfaceSlopeDegrees(float x, float z, float& outDegrees) const
    {
        if (!m_HeightField || !m_HeightField->Contains(x, z))
        {
            return false;
        }
        const auto normal = m_HeightField->SampleNormal(x, z, Terrain::TerrainNormalKind::Face, 0u);
        if (!std::isfinite(normal.Y))
        {
            return false;
        }
        outDegrees = std::acos(std::clamp(normal.Y, -1.0f, 1.0f)) * kDegreesPerRadian;
        return true;
    }

    float CookedTerrainNavSource::SampleWaterDepth(float x, float z) const
    {
        if (!HasWaterLayer() || !m_HeightField->Contains(x, z))
        {
            return 0.0f;
        }
        const auto layout = m_HeightField->GetGridLayout();
        const size_t column = static_cast<size_t>(std::round((x - layout.FirstX) / layout.Spacing));
        const size_t row = static_cast<size_t>(std::round((z - layout.FirstZ) / layout.Spacing));
        return m_WaterDepths[row * layout.Columns + column];
    }

    uint8_t CookedTerrainNavSource::SampleGrassDensity(float x, float z) const
    {
        return SampleGrass(m_pGrass, m_GrassSettings, x, z);
    }
}

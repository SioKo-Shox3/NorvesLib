// ナビの焼きに使う実行時と cook 時の地形・草の読み口を定義する。
#pragma once

#include "AI/Ports/INavTerrainSource.h"
#include "Asset/AssetPackageFormat.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core::Asset
{
    struct CookedTerrainData;
}

namespace NorvesLib::Core::Rendering::Terrain
{
    class TerrainHeightField;
    class TerrainSystem;
}

namespace NorvesLib::Core::Vegetation
{
    class GrassField;
}

namespace NorvesLib::Modules::AI
{
    struct NavGrassCostSettings
    {
        /// 草の高さによるコストが最大に達する高さ [m]。
        float ReferenceHeightMeters = 0.6f;
    };

    /// 密度と基準高に対する高さの比をそれぞれ 0～1 に収め、積を 0～255 に丸める。
    /// 入力が非有限、または基準高が 0 以下なら 0 を返す。
    uint8_t ComputeNavGrassQ(float density, float heightMeters, const NavGrassCostSettings& settings);

    /// WDP0 は各タイルに LayerEncodingEmbeddedNvtex で格納する水深層。層がなければ水深は 0 m。
    /// 標本は高さと同じ (TileCells + 1)² 格子で、隣接タイルは共有辺に同じ値を持つ。
    inline constexpr auto kNavWaterDepthLayerFourCC = Core::Asset::MakeAssetPackageFourCC('W', 'D', 'P', '0');
    /// NVTRN の水深層に記録する意味の文字列。
    inline constexpr char kNavWaterDepthLayerSemantic[] = "terrain.water.depth";
    /// 線形の R8UNorm または R16UNorm の正規化値にこの値を掛けると水深 [m] になる。
    inline constexpr float kNavWaterDepthLayerMaxMeters = 8.0f;

    /// GameThread 専用。地形と草の寿命は呼び出し側が保証する。
    class EngineNavTerrainSource final : public INavTerrainSource
    {
    public:
        explicit EngineNavTerrainSource(const Core::Rendering::Terrain::TerrainSystem* terrain,
                                        const Core::Vegetation::GrassField* grass = nullptr,
                                        const NavGrassCostSettings& settings = {});

        float SampleHeight(float x, float z) const override;
        bool SampleSurfaceSlopeDegrees(float x, float z, float& outDegrees) const override;
        float SampleWaterDepth(float x, float z) const override;
        uint8_t SampleGrassDensity(float x, float z) const override;

    private:
        const Core::Rendering::Terrain::TerrainSystem* m_pTerrain;
        const Core::Vegetation::GrassField* m_pGrass;
        NavGrassCostSettings m_GrassSettings;
    };

    /// NVTRN から高さ場と水深格子を所有する。初期化後、借用する草を固定したまま複数スレッドから照会できる。
    class CookedTerrainNavSource final : public INavTerrainSource
    {
    public:
        /// 成功時に地形を入れ替える。草は照会が終わるまで呼び出し側が保持する。
        bool Initialize(const Core::Asset::CookedTerrainData& terrain, const Core::Vegetation::GrassField* grass,
                        const NavGrassCostSettings& settings, Core::Container::AnsiString& outError);
        bool HasWaterLayer() const { return !m_WaterDepths.empty(); }

        float SampleHeight(float x, float z) const override;
        bool SampleSurfaceSlopeDegrees(float x, float z, float& outDegrees) const override;
        float SampleWaterDepth(float x, float z) const override;
        uint8_t SampleGrassDensity(float x, float z) const override;

    private:
        Core::Container::TSharedPtr<const Core::Rendering::Terrain::TerrainHeightField> m_HeightField;
        Core::Container::VariableArray<float> m_WaterDepths;
        const Core::Vegetation::GrassField* m_pGrass = nullptr;
        NavGrassCostSettings m_GrassSettings;
    };
}

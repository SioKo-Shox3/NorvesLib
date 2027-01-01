// メートル単位の高さ格子を NVTRN v0 に焼き込む API。
#pragma once
#include "HeightfieldImport.h"
#include "TerrainMasks.h"
#include "Asset/CookedTerrainFormat.h"

namespace NorvesLib::Tools::AssetCook
{
    // NRM0: 世界座標（y が上）の単位法線の x・z を RG8 に入れ、y は sqrt(max(0, 1 - x² - z²)) で復元する。
    inline constexpr Core::Asset::AssetPackageFourCC TerrainNormalLayerFourCC = Core::Asset::MakeAssetPackageFourCC('N', 'R', 'M', '0');
    // R=凹み度、空なら書かない。
    inline constexpr Core::Asset::AssetPackageFourCC TerrainPuddleLayerFourCC = Core::Asset::CookedTerrainFormatV0::PuddleLayerFourCC;
    inline constexpr const char* TerrainHeightSemantic = "height";
    inline constexpr const char* TerrainNormalSemantic = "normal.world.xz";

    // 入力画像の全矩形を外周の矩形へ対応させる。格子寸法が違う場合は双線形補間する。
    struct TerrainOuterRingInput
    {
        TerrainHeightGrid Grid;
        double CellSizeM = 16.0;
        double WidthM = 0.0;
        double BlendM = 256.0;
    };

    struct TerrainLayerInstance;

    struct TerrainBuildSettings
    {
        double CellSizeM = 1.0;    // 有限で正。
        uint32_t TileCells = 128;  // 2 の冪で 8..1024。grid の幅・高さは TileCells*N+1。
        const TerrainMaskFields* Masks = nullptr; // null なら recipe 由来の層を省く。
        const TerrainOuterRingInput* OuterRing = nullptr; // null なら従来の v0.0 経路。
        Core::Container::Span<const TerrainLayerInstance> Layers{}; // 計算済みの層を登録順に借りる。
    };

    struct TerrainBuildResult
    {
        Core::Container::VariableArray<uint8_t> NvtrnBytes;
        uint32_t TileCountX = 0;
        uint32_t TileCountZ = 0;
        uint32_t LodCount = 0;
        float HeightMinM = 0.0f;
        float HeightMaxM = 0.0f;
    };

    // 計算後の高さから法線・量子化した高さ・外周との境界を作り、タイルごとに LOD 誤差・AABB を求める。
    // NVTRN v0 には HGT0・NRM0、マスク、登録した層の順で書く。各層の出力は GetOutputs の順に並べる。
    // 同じ入力からは同じバイト列を生成する。
    [[nodiscard]] bool BuildCookedTerrain(const TerrainHeightGrid& grid, const TerrainBuildSettings& settings,
                                          TerrainBuildResult& outResult, Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook

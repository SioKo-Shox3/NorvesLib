// 地形スペックと、参照入力をまとめて焼き込む API。
#pragma once
#include "HeightfieldImport.h"
#include "TerrainCooker.h"
#include "TerrainLayers/TerrainLayerRegistry.h"
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    struct TerrainOuterRingSpec
    {
        std::filesystem::path HeightSourcePath;
        HeightImportDesc Import;
        double CellSizeM = 16.0;
        double WidthM = 0.0;
        double BlendM = 256.0;
    };

    // 解析した層を所有するため、移動だけを許す。
    struct TerrainSpec
    {
        TerrainSpec() = default;
        TerrainSpec(TerrainSpec&&) = default;
        TerrainSpec& operator=(TerrainSpec&&) = default;

        std::filesystem::path SpecPath;          // 絶対パス。
        std::filesystem::path HeightSourcePath;  // スペックの場所を基準に解決した絶対パス。
        HeightImportDesc Import;                 // Scale/Offset に換算済み。TileCells・CellSizeM も入れる。
        double CellSizeM = 1.0;
        uint32_t TileCells = 128;
        uint64_t Seed = 0;
        bool bHasRecipe = false;
        TerrainRecipe Recipe;
        bool bHasOuterRing = false;
        TerrainOuterRingSpec OuterRing;
        Core::Container::VariableArray<TerrainLayerInstance> Layers; // recipe の有無にかかわらず、動く層を登録順に保持する。
    };

    // スペック JSON と登録した層の節を解析する。相対パスは specPath の親ディレクトリを基準に解決する。
    [[nodiscard]] bool ParseTerrainSpec(Core::Container::Span<const uint8_t> specBytes, const std::filesystem::path& specPath,
                                        TerrainSpec& outSpec, Core::Container::AnsiString& outError);

    struct TerrainSpecCookResult
    {
        TerrainSpec Spec;
        TerrainBuildResult Build;
        uint64_t SourceHash = 0;  // スペックと参照した全入力のバイト列から求める。
        uint32_t SourceWidth = 0;
        uint32_t SourceHeight = 0;
        uint32_t SourceBitDepth = 0;
        Core::Container::VariableArray<std::filesystem::path> InputFiles; // 先頭がスペック、続けて参照した順。
        Core::Container::VariableArray<Core::Container::AnsiString> Warnings; // 高さ・外周の取り込みと層の計算で出た警告。
    };

    // スペックと参照入力を読み、層の計算と recipe のマスク生成を行って NVTRN にまとめる。
    [[nodiscard]] bool CookTerrainSpecFile(const std::filesystem::path& specPath, TerrainSpecCookResult& outResult,
                                           Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook

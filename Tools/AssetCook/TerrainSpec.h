// 地形スペックと、参照入力をまとめて焼き込む API。
#pragma once
#include "HeightfieldImport.h"
#include "TerrainCooker.h"
#include "TerrainMasks.h"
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
        bool bHasOuterRing = false;
        TerrainOuterRingSpec OuterRing;
        Core::Container::VariableArray<TerrainLayerInstance> Layers; // この記述で計算する層を登録順に保持する。
    };

    // スペック JSON と登録した層の節を解析する。相対パスは specPath の親ディレクトリを基準に解決する。
    [[nodiscard]] bool ParseTerrainSpec(Core::Container::Span<const uint8_t> specBytes, const std::filesystem::path& specPath,
                                        TerrainSpec& outSpec, Core::Container::AnsiString& outError);

    struct TerrainSpecCookResult
    {
        TerrainSpec Spec; // 焼き込み後は Layers を空にして返す。
        TerrainBuildResult Build;
        uint64_t SourceHash = 0;  // スペックと参照した全入力のバイト列から求める。
        uint32_t SourceWidth = 0;
        uint32_t SourceHeight = 0;
        uint32_t SourceBitDepth = 0;
        Core::Container::VariableArray<std::filesystem::path> InputFiles; // 先頭がスペック、続けて参照した順。
        Core::Container::VariableArray<Core::Container::AnsiString> Warnings; // 高さ・外周の取り込みと層の計算で出た警告。
        // 地形の資産に添えて実行時に読む保護領域の一覧（protection_regions.v0、UTF-8 の JSON）。節がなければ空。
        Core::Container::VariableArray<uint8_t> ProtectionRegionList;
    };

    // スペックと参照入力を読み、登録した層を計算して NVTRN にまとめる。
    // outGrassDensity を指定すると、成功時に適性を掛ける前の密度を全体格子の順で返す。recipe がなければ空にする。
    [[nodiscard]] bool CookTerrainSpecFile(const std::filesystem::path& specPath, TerrainSpecCookResult& outResult,
                                           Core::Container::AnsiString& outError,
                                           Core::Container::VariableArray<double>* outGrassDensity = nullptr);
} // namespace NorvesLib::Tools::AssetCook

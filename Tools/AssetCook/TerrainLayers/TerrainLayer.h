// 地形の層が節の読み取りからタイルの出力までに使う情報と操作。
#pragma once

#include "TerrainLayerGrid.h"
#include "TerrainLayerTiles.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/CookedTerrainFormat.h"
#include "Text/JsonDocument.h"

#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    struct TerrainLayerSpecContext
    {
        const std::filesystem::path& SpecPath;
        const char* SpecKey;
        double CellSizeM;
        uint32_t TileCells;
    };

    // ハッシュと入力一覧は地形の焼き込み結果が所有する。
    class TerrainLayerInputReader
    {
    public:
        TerrainLayerInputReader(uint64_t& sourceHash, Core::Container::VariableArray<std::filesystem::path>& inputFiles) noexcept;
        [[nodiscard]] bool Read(const std::filesystem::path& path, Core::Container::VariableArray<uint8_t>& bytes,
                                Core::Container::AnsiString& error);

    private:
        uint64_t& m_SourceHash;
        Core::Container::VariableArray<std::filesystem::path>& m_InputFiles;
    };

    struct TerrainLayerComputeContext
    {
        TerrainLayerGrid& Grid;
        uint32_t Seed;
        bool bFlipZ;
        TerrainLayerInputReader& Inputs;
        Core::Container::VariableArray<Core::Container::AnsiString>& Warnings;
        // 地形の資産に添えて実行時に読む保護領域の一覧（protection_regions.v0、UTF-8 の JSON）。
        Core::Container::VariableArray<uint8_t>& ProtectionRegionList;
        Core::Container::VariableArray<Core::Asset::CookedTerrainSurfaceHole>& SurfaceHoles;
    };

    // 色空間はすべて線形。形式は R8・RG8・RGBA8・R16 の UNorm に限る。
    struct TerrainLayerOutput
    {
        static constexpr Core::Asset::CookedTextureColorSpace ColorSpace = Core::Asset::CookedTextureColorSpace::Linear;
        Core::Asset::AssetPackageFourCC FourCC = 0;
        Core::Asset::CookedTexturePixelFormat PixelFormat{};
        Core::Container::AnsiString Semantic;
    };

    class ITerrainLayer
    {
    public:
        virtual ~ITerrainLayer() = default;

        // 常に動く層には SpecKey が nullptr、section が無効な状態で渡る。節を読まずに初期化する。
        [[nodiscard]] virtual bool ParseSpec(const TerrainLayerSpecContext& context, const Core::JsonValue& section,
                                             Core::Container::AnsiString& error) = 0;
        [[nodiscard]] virtual bool Compute(TerrainLayerComputeContext& context, Core::Container::AnsiString& error) = 0;

        // 計算後、空の配列に出力を宣言順に追加する。高さだけを変える層は何も追加しない。
        virtual void GetOutputs(Core::Container::VariableArray<TerrainLayerOutput>& out) const = 0;
        // outputIndex はこの層が宣言した出力の中での番号（0 始まり）。
        [[nodiscard]] virtual bool CutTile(size_t outputIndex, const TerrainLayerTile& tile,
                                          Core::Container::VariableArray<uint8_t>& outBytes, Core::Container::AnsiString& error) const = 0;
    };
} // namespace NorvesLib::Tools::AssetCook

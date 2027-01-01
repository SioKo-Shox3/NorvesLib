#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/CookedTerrainFormat.h"
#include "Container/VariableArray.h"
#include "Rendering/Terrain/TerrainHeightField.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace NorvesLib::Core::Rendering::Terrain
{
    /// 格子の高さ場の中身。頂点 (column, row) はエンジンの (FirstX + column × Spacing, FirstZ + row × Spacing)。
    /// 行 0 が北端（-Z の端）で、列 0 が西端（-X の端）
    struct TerrainHeightField::GridData
    {
        /// float32 の little-endian、行優先、見出しなし（Columns × Rows × 4 バイト）
        Asset::AssetBlob Bytes;
        uint32_t Columns = 0;
        uint32_t Rows = 0;
        double FirstX = 0.0;
        double FirstZ = 0.0;
        double Spacing = 1.0;
        uint32_t SplatLayerCount = 0;
        /// 頂点ごとに SplatLayerCount バイト、行優先
        Container::VariableArray<uint8_t> SplatWeights;
        Container::VariableArray<Container::AnsiString> SplatLayerNames;
        /// 頂点ごとに 1 バイト、行優先（Columns × Rows）。層が無ければ空
        Container::VariableArray<uint8_t> PuddlePotential;
        /// 環境条件は頂点ごとに RGBA の 4 バイト、行優先。ENV0 が無ければ空
        Container::VariableArray<uint8_t> Environment;
        /// HOL0 は各升目の左上の頂点に 255 か 0 を持つ。右端と下端は 0。層が無ければ空
        Container::VariableArray<uint8_t> HoleMarks;
        Container::VariableArray<Asset::CookedTerrainSurfaceHole> SurfaceHoles;
        /// 地表の穴の区間を、行優先での先頭の添字順に並べる
        struct HoleSpan
        {
            size_t First;
            uint32_t Id;
        };
        Container::VariableArray<HoleSpan> HoleSpans;
        uint32_t TileCells = 0;
        uint32_t TileCountX = 0;
        uint32_t TileCountZ = 0;
        /// 造成の後の頂点の高さ（造成の範囲を囲む頂点の矩形だけ。行優先）。造成が無ければ空
        Container::VariableArray<float> GradedHeights;
        uint32_t GradedFirstColumn = 0;
        uint32_t GradedFirstRow = 0;
        uint32_t GradedColumns = 0;
        uint32_t GradedRows = 0;

        static constexpr uint32_t kLodCount = TerrainHeightField::kHeightLodCount;

        /// 各セルが覆う全頂点の高さの範囲（行優先。外周のセルは残りの升目を覆う）
        struct LodLevel
        {
            uint32_t Stride = 0;
            uint32_t CellColumns = 0;
            uint32_t CellRows = 0;
            Container::VariableArray<float> MinHeight;
            Container::VariableArray<float> MaxHeight;
        };

        float MinHeight = 0.0f;
        float MaxHeight = 0.0f;
        /// 段 0 は表を持たず、段 1〜3 はそれぞれ stride 2・4・8
        LodLevel Lods[kLodCount];

        /// 格子の範囲内の点に最も近い頂点の、行優先の添字
        size_t NearestVertexIndex(float x, float z) const;

        /// 地表の穴の表から、HOL0 と照合する印と番号を引く区間を作る
        bool BuildSurfaceHoles(const Asset::CookedTerrainData& terrain, Container::AnsiString& outError);
        uint32_t CellHoleId(uint32_t column, uint32_t row) const;
        /// 格子座標に接する升目がすべて地表の穴なら番号を返す。開閉を渡した場合はすべて開いていることも求める
        uint32_t HoleIdAt(double u, double v, const TerrainHoleStates* requiredOpen) const;

        /// 接する升目のうち、常駐していて地表の穴が開いていないものを探す。SampleHeight の升目を優先する。
        /// 見つからなければ、開いた地表の穴が接しているかを outOverOpenHole に返す。
        bool FindGroundCell(double u, double v, const TerrainTileResidency* residency, const TerrainHoleStates* holes,
            uint32_t& outColumn, uint32_t& outRow, bool* outOverOpenHole = nullptr) const;

        /// 最細の升目が属するタイルの番号
        uint32_t CellTileId(uint32_t column, uint32_t row) const
        {
            if (TileCells == 0u)
            {
                return kInvalidTerrainTileId;
            }
            const uint32_t tx = std::min(column / TileCells, TileCountX - 1u);
            const uint32_t tz = std::min(row / TileCells, TileCountZ - 1u);
            return tz * TileCountX + tx;
        }

        /// ファイルの値
        float FileAt(uint32_t column, uint32_t row) const
        {
            float value = 0.0f;
            std::memcpy(&value, Bytes.GetData() + (static_cast<size_t>(row) * Columns + column) * sizeof(float),
                        sizeof(float));
            return value;
        }

        /// 頂点の高さ（造成の範囲は造成の後の値）
        float At(uint32_t column, uint32_t row) const
        {
            // 符号なしの引き算なので、矩形の左・上の外は大きな値になって外と判定される
            const uint32_t localColumn = column - GradedFirstColumn;
            const uint32_t localRow = row - GradedFirstRow;
            if (localColumn < GradedColumns && localRow < GradedRows)
            {
                return GradedHeights[static_cast<size_t>(localRow) * GradedColumns + localColumn];
            }
            float value = 0.0f;
            std::memcpy(&value, Bytes.GetData() + (static_cast<size_t>(row) * Columns + column) * sizeof(float),
                        sizeof(float));
            return value;
        }

        /// 造成後の頂点から、各段のセルと格子全体の高さの範囲を作る
        void BuildLodBounds();
    };
} // namespace NorvesLib::Core::Rendering::Terrain

// 地形の層を計算する順序と、各段で共有する全体格子。
#pragma once

#include "HeightfieldImport.h"

namespace NorvesLib::Tools::AssetCook
{
    enum class TerrainLayerStage : uint8_t
    {
        Shape,
        WaterCarve,
        Hole,
        Surface, // 確定した高さから法線や地表のマスクを求める段。
        Environment,
        Protection,
        Trail,
        SpeciesDensity,
        Count
    };

    enum class TerrainGridField : uint8_t
    {
        FilledHeightM,    // 窪地を埋めた高さ [m]。元の標本の高さ以上、格子の最高点以下。
        FlowAccumulation, // 自分を含む流入標本数 [個]。1..Width*Height。
        Wetness,          // 湿りの強さ [無次元、0..1]。
        DryGrass,         // 枯れ草の割合 [無次元、0..1]。
        Road,             // 道の強さ [無次元、0..1]。
        Rock,             // 岩の割合 [無次元、0..1]。
        WaterSurfaceM,    // 水面の高さ [m]。負の値を含む有限値。水の有無は水深で判定する。
        WaterDepthM,      // 水深 [m]。0 以上、0 は水なし。
        WaterDistanceM,   // 岸からの距離 [m]。0 以上。
        Hole,             // この標本を最小の角に持つ升目の穴 [無次元、0 は地表、1 は穴]。
        SunExposure,      // 相対的な日当たり [無次元、0..1]。
        WindExposure,     // 相対的な風当たり [無次元、0..1]。
        SoilDepth,        // 相対的な土の深さ [無次元、0..1]。
        Protection,       // 保護の強さ [無次元、0 は保護なし、1 は凍結、範囲は 0..1]。
        GrassDensity,     // 抑えとペイントを適用した草の密度 [無次元、0 以上、1 を超えることがある]。
        NoTrail,          // 踏み跡による道の形成を抑える強さ [無次元、0..1]。未公開なら 0 とみなす。
        Count
    };

    struct TerrainLayerInstance;
    struct TerrainLayerComputeContext;

    // 高さも各値も index = z * Width + x。公開済みの配列は格子が所有する。
    class TerrainLayerGrid
    {
    public:
        TerrainLayerGrid() = default;
        TerrainLayerGrid(const TerrainLayerGrid&) = delete;
        TerrainLayerGrid& operator=(const TerrainLayerGrid&) = delete;

        // 取り込んだ高さを一度だけ受け取る。配列の所有権は検査に成功したときだけ移す。
        [[nodiscard]] bool Initialize(TerrainHeightGrid&& heights, double cellSizeM, Core::Container::AnsiString& error);
        [[nodiscard]] const TerrainHeightGrid& GetHeights() const noexcept;
        [[nodiscard]] double GetCellSizeM() const noexcept;
        [[nodiscard]] bool HasField(TerrainGridField field) const noexcept;
        // 未公開なら空を返す。既定値は使う層が決める。
        [[nodiscard]] Core::Container::Span<const double> GetField(TerrainGridField field) const noexcept;

        [[nodiscard]] bool PublishField(TerrainGridField field, Core::Container::VariableArray<double>&& values,
                                        Core::Container::AnsiString& error);
        [[nodiscard]] bool ReplaceHeights(Core::Container::VariableArray<double>&& heightsM, Core::Container::AnsiString& error);
        [[nodiscard]] bool EnsureFlow(Core::Container::AnsiString& error);

    private:
        friend bool RunTerrainLayerStages(Core::Container::Span<const TerrainLayerInstance> layers,
                                          TerrainLayerComputeContext& context, Core::Container::AnsiString& error);
        [[nodiscard]] bool BeginStage(TerrainLayerStage stage, Core::Container::AnsiString& error);

        TerrainHeightGrid m_Heights;
        double m_CellSizeM = 0.0;
        TerrainLayerStage m_Stage = TerrainLayerStage::Count;
        Core::Container::VariableArray<double> m_Fields[static_cast<size_t>(TerrainGridField::Count)];
    };
} // namespace NorvesLib::Tools::AssetCook

#pragma once

#include "Container/Span.h"
#include "Container/String.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    // 異常判定と UV 被覆に使う暫定値。
    inline constexpr double ModelAnalysisNormalLengthTolerance = 1e-3;
    inline constexpr double ModelAnalysisWeightSumTolerance = 1e-3;
    inline constexpr uint32_t ModelAnalysisUvRasterSize = 1024;

    struct ModelAnalysisInput
    {
        Core::Container::Span<const float> Positions;  // 頂点ごとに 3 要素。
        Core::Container::Span<const float> Normals;    // 頂点ごとに 3 要素。空なら検査しない。
        Core::Container::Span<const float> TexCoords;  // 頂点ごとに 2 要素。空なら検査しない。
        Core::Container::Span<const uint32_t> Indices; // 三角形リスト。
        Core::Container::Span<const uint32_t> Joints;  // 頂点ごとに InfluencesPerVertex 要素。空なら検査しない。
        Core::Container::Span<const float> Weights;    // Joints と同じ並び。
        uint32_t InfluencesPerVertex = 0;
    };

    struct ModelAnalysisResult
    {
        uint64_t VertexCount = 0, TriangleCount = 0;
        uint64_t InvalidNormalVertices = 0; // 非有限、または長さと 1 の差が許容値を超える法線。
        uint64_t ZeroAreaTriangles = 0;    // XY、YZ、ZX への投影の面積がすべて 0、または頂点位置に非有限の座標を含む三角形。
        bool bHasTexCoords = false;
        uint64_t UvOutOfRangeVertices = 0; // 非有限、または [0,1] の範囲外の UV。
        uint64_t UvCoveredTexels = 0;      // 1 回以上塗られた texel。
        uint64_t UvOverlappedTexels = 0;   // 2 回以上塗られた texel。
        double UvOverlapRatio = 0;         // 覆われた texel に対する重なりの割合。
        bool bHasInfluences = false;
        uint64_t WeightSumOffVertices = 0;      // 重みの合計と 1 の差が許容値を超えるか、非有限の重みを含む頂点。
        uint64_t ZeroInfluenceVertices = 0;    // 正の重みを持たない頂点。合計の判定とは独立に数える。
        double MaxWeightQuantizationError = 0; // 有限の重みを 8 bit に丸めて戻したときの最大差。
    };

    // 配列の長さやインデックスが不正なら false を返し、out を変更しない。
    [[nodiscard]] bool AnalyzeModelGeometry(const ModelAnalysisInput& input, ModelAnalysisResult& out,
                                            Core::Container::AnsiString& error);
} // 名前空間 NorvesLib::Tools::AssetCook

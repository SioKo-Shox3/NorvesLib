#include "Tools/AssetCook/ModelAnalysis.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using namespace NorvesLib::Tools::AssetCook;

namespace
{
    void AssertRejected(const ModelAnalysisInput& input)
    {
        ModelAnalysisResult out;
        out.VertexCount = 11;
        out.TriangleCount = 12;
        out.InvalidNormalVertices = 13;
        out.ZeroAreaTriangles = 14;
        out.bHasTexCoords = true;
        out.UvOutOfRangeVertices = 15;
        out.UvCoveredTexels = 16;
        out.UvOverlappedTexels = 17;
        out.UvOverlapRatio = 0.25;
        out.bHasInfluences = true;
        out.WeightSumOffVertices = 18;
        out.ZeroInfluenceVertices = 19;
        out.MaxWeightQuantizationError = 0.5;
        NorvesLib::Core::Container::AnsiString error;
        assert(!AnalyzeModelGeometry(input, out, error));
        assert(!error.empty());
        assert(out.VertexCount == 11 && out.TriangleCount == 12);
        assert(out.InvalidNormalVertices == 13 && out.ZeroAreaTriangles == 14);
        assert(out.bHasTexCoords && out.UvOutOfRangeVertices == 15);
        assert(out.UvCoveredTexels == 16 && out.UvOverlappedTexels == 17 && out.UvOverlapRatio == 0.25);
        assert(out.bHasInfluences && out.WeightSumOffVertices == 18 && out.ZeroInfluenceVertices == 19);
        assert(out.MaxWeightQuantizationError == 0.5);
    }
} // namespace

int main()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 2, 0, 0};
    const float normals[] = {nan, 0, 1, 0.5f, 0, 0, 0, 0, 1, 1, 0, 0};
    const float texCoords[] = {0, 0, 1.25f, 0, 0, -0.5f, 0.25f, 0.25f};
    const uint32_t indices[] = {0, 1, 3, 0, 1, 2};
    const uint32_t joints[] = {0, 1, 0, 1, 0, 1, 0, 1};
    const float weights[] = {0.4f, 0.5f, 0, 0, 1, 0, 1, 0};
    ModelAnalysisInput input = {positions, normals, texCoords, indices, joints, weights, 2};
    ModelAnalysisResult out;
    NorvesLib::Core::Container::AnsiString error = "古いエラー";
    assert(AnalyzeModelGeometry(input, out, error));
    assert(error.empty());
    assert(out.VertexCount == 4 && out.TriangleCount == 2);
    assert(out.InvalidNormalVertices == 2 && out.ZeroAreaTriangles == 1);
    assert(out.bHasTexCoords && out.UvOutOfRangeVertices == 2);
    assert(out.bHasInfluences && out.WeightSumOffVertices == 1 && out.ZeroInfluenceVertices == 1);

    const float quantizedWeights[] = {1.5f / 255.0f, 1.0f - 1.5f / 255.0f, 0, 0, 1, 0, 0, 1};
    ModelAnalysisInput quantization = {positions, {}, {}, {}, joints, quantizedWeights, 2};
    assert(AnalyzeModelGeometry(quantization, out, error));
    assert(out.WeightSumOffVertices == 0 && out.ZeroInfluenceVertices == 1);
    assert(std::abs(out.MaxWeightQuantizationError - 1.0 / 510.0) < 1e-6);

    const float squarePositions[] = {
        0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0,
        2, 0, 0, 3, 0, 0, 3, 1, 0, 2, 1, 0};
    const float squareUvs[] = {
        0, 0, 0.5f, 0, 0.5f, 0.5f, 0, 0.5f,
        0.25f, 0, 0.75f, 0, 0.75f, 0.5f, 0.25f, 0.5f};
    // 片方の三角形だけ逆向きにして共有辺の規則も確かめる。
    const uint32_t squareIndices[] = {0, 1, 2, 3, 2, 0, 4, 5, 6, 7, 6, 4};
    ModelAnalysisInput squares = {squarePositions, {}, squareUvs, squareIndices};
    assert(AnalyzeModelGeometry(squares, out, error));
    assert(out.bHasTexCoords && !out.bHasInfluences);
    assert(out.UvOutOfRangeVertices == 0);
    assert(out.UvCoveredTexels == 393216 && out.UvOverlappedTexels == 131072);
    assert(std::abs(out.UvOverlapRatio - 1.0 / 3.0) < 1e-12);

    squares.Indices = {squareIndices, size_t{6}};
    assert(AnalyzeModelGeometry(squares, out, error));
    assert(out.UvCoveredTexels == 262144 && out.UvOverlappedTexels == 0 && out.UvOverlapRatio == 0);
    const uint32_t reversedSquare[] = {2, 1, 0, 0, 2, 3};
    squares.Indices = reversedSquare;
    assert(AnalyzeModelGeometry(squares, out, error));
    assert(out.UvCoveredTexels == 262144 && out.UvOverlappedTexels == 0);

    const uint32_t tripledSquare[] = {
        0, 1, 2, 3, 2, 0, 0, 1, 2, 3, 2, 0, 0, 1, 2, 3, 2, 0};
    squares.Indices = tripledSquare;
    assert(AnalyzeModelGeometry(squares, out, error));
    assert(out.UvCoveredTexels == 262144 && out.UvOverlappedTexels == 262144 && out.UvOverlapRatio == 1);

    // 水平な共有辺を texel 中心に通して半開区間を確かめる。
    const float splitPositions[] = {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 2, 1, 0, 2, 2, 0};
    const float splitUvs[] = {0, 0, 0.5f, 0, 0.5f, 0.25048828125f,
                              0, 0.25048828125f, 0.5f, 0.5f, 0, 0.5f};
    const uint32_t splitIndices[] = {0, 1, 2, 0, 2, 3, 3, 2, 4, 3, 4, 5};
    ModelAnalysisInput split = {splitPositions, {}, splitUvs, splitIndices};
    assert(AnalyzeModelGeometry(split, out, error));
    assert(out.UvCoveredTexels == 262144 && out.UvOverlappedTexels == 0);

    const float verticalUvs[] = {0, 0, 0.25048828125f, 0, 0.25048828125f, 0.5f,
                                 0, 0.5f, 0.5f, 0, 0.5f, 0.5f};
    const uint32_t verticalIndices[] = {0, 1, 2, 0, 2, 3, 1, 4, 5, 1, 5, 2};
    ModelAnalysisInput vertical = {splitPositions, {}, verticalUvs, verticalIndices};
    assert(AnalyzeModelGeometry(vertical, out, error));
    assert(out.UvCoveredTexels == 262144 && out.UvOverlappedTexels == 0);

    const float clippedUvs[] = {-0.5f, 0, 0.5f, 0, 0.5f, 0.5f, -0.5f, 0.5f};
    const uint32_t clippedIndices[] = {0, 1, 2, 3, 2, 0};
    ModelAnalysisInput clipped = {positions, {}, clippedUvs, clippedIndices};
    assert(AnalyzeModelGeometry(clipped, out, error));
    assert(out.UvOutOfRangeVertices == 2);
    assert(out.UvCoveredTexels == 262144 && out.UvOverlappedTexels == 0);

    const float invalidUvs[] = {nan, 0, 0, 0, 0.5f, 0, 1, 0};
    const uint32_t invalidUvIndices[] = {0, 1, 2, 1, 2, 3};
    ModelAnalysisInput invalidUv = {positions, {}, invalidUvs, invalidUvIndices};
    assert(AnalyzeModelGeometry(invalidUv, out, error));
    assert(out.UvOutOfRangeVertices == 1 && out.UvCoveredTexels == 0 && out.UvOverlapRatio == 0);

    // 大きくはみ出した三角形でも、辺の符号を丸めで失わない。
    const float largeUvs[] = {1e20f, 1e20f, -1e20f, -1e20f, 0, 1};
    const uint32_t largeUvIndices[] = {0, 1, 2};
    ModelAnalysisInput largeUv = {{positions, size_t{9}}, {}, largeUvs, largeUvIndices};
    assert(AnalyzeModelGeometry(largeUv, out, error));
    assert(out.UvCoveredTexels == 523776 && out.UvOverlappedTexels == 0);

    const float infinite = std::numeric_limits<float>::infinity();
    const float unusualWeights[] = {infinite, 0, nan, 1, -1, 0, 1.5f, -0.5f};
    ModelAnalysisInput unusual = {positions, {}, {}, indices, joints, unusualWeights, 2};
    assert(AnalyzeModelGeometry(unusual, out, error));
    assert(!out.bHasTexCoords && out.bHasInfluences);
    assert(out.WeightSumOffVertices == 2 && out.ZeroInfluenceVertices == 1);
    assert(out.MaxWeightQuantizationError == 1);

    const float nonFinitePositions[] = {0, 0, 0, infinite, 0, 0, 0, 1, 0};
    const uint32_t oneTriangle[] = {0, 1, 2};
    ModelAnalysisInput nonFinitePosition = {nonFinitePositions, {}, {}, oneTriangle};
    assert(AnalyzeModelGeometry(nonFinitePosition, out, error));
    assert(out.ZeroAreaTriangles == 1);

    ModelAnalysisInput empty;
    assert(AnalyzeModelGeometry(empty, out, error));
    assert(out.VertexCount == 0 && out.TriangleCount == 0 && !out.bHasTexCoords && !out.bHasInfluences);

    ModelAnalysisInput invalid = input;
    invalid.Positions = {positions, size_t{11}};
    AssertRejected(invalid);
    invalid = input;
    invalid.Normals = {normals, size_t{3}};
    AssertRejected(invalid);
    invalid = input;
    invalid.TexCoords = {texCoords, size_t{2}};
    AssertRejected(invalid);
    invalid = input;
    invalid.Indices = {indices, size_t{5}};
    AssertRejected(invalid);
    invalid = input;
    invalid.Indices = {nullptr, size_t{3}};
    AssertRejected(invalid);
    invalid = input;
    const uint32_t badIndices[] = {0, 1, 4};
    invalid.Indices = badIndices;
    AssertRejected(invalid);
    invalid = input;
    invalid.InfluencesPerVertex = 0;
    AssertRejected(invalid);
    invalid = input;
    invalid.Joints = {};
    AssertRejected(invalid);
    invalid = input;
    invalid.Weights = {weights, size_t{7}};
    AssertRejected(invalid);

    std::cout << "ModelAnalysisTest PASS: geometry_uv_influences_invalid_input\n";
    return 0;
}

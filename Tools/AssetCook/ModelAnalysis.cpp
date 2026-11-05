#include "ModelAnalysis.h"

#include "Container/VariableArray.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        struct UvPoint
        {
            double X;
            double Y;
        };

        struct UvEdge
        {
            UvPoint Start;
            UvPoint End;
            double Dx;
            double Dy;
            bool bReversed;
            bool bInclusive;
        };

        UvEdge MakeEdge(UvPoint a, UvPoint b)
        {
            const double directedDx = b.X - a.X;
            const double directedDy = b.Y - a.Y;
            const bool bInclusive = directedDy < 0 || (directedDy == 0 && directedDx < 0);
            const bool bReversed = a.X > b.X || (a.X == b.X && a.Y > b.Y);
            if (bReversed)
            {
                std::swap(a, b);
            }
            return {a, b, b.X - a.X, b.Y - a.Y, bReversed, bInclusive};
        }

        int ExactSumSign(const double (&terms)[6])
        {
            double expansion[6] = {};
            size_t count = 0;
            for (const double term : terms)
            {
                double next[6];
                size_t nextCount = 0;
                double sum = term;
                for (size_t i = 0; i < count; ++i)
                {
                    // 丸め誤差を別の項として保持し、合計の符号を失わない。
                    const double combined = sum + expansion[i];
                    const double virtualAddend = combined - sum;
                    const double remainder = (sum - (combined - virtualAddend)) + (expansion[i] - virtualAddend);
                    if (remainder != 0)
                    {
                        next[nextCount++] = remainder;
                    }
                    sum = combined;
                }
                if (sum != 0 || nextCount == 0)
                {
                    next[nextCount++] = sum;
                }
                count = nextCount;
                for (size_t i = 0; i < count; ++i)
                {
                    expansion[i] = next[i];
                }
            }
            for (size_t i = count; i > 0; --i)
            {
                if (expansion[i - 1] != 0)
                {
                    return expansion[i - 1] > 0 ? 1 : -1;
                }
            }
            return 0;
        }

        int EdgeSign(const UvEdge& edge, UvPoint point)
        {
            // 両方向の共有辺で同一の式を評価し、結果の符号だけ反転する。
            const double left = edge.Dx * (point.Y - edge.Start.Y);
            const double right = edge.Dy * (point.X - edge.Start.X);
            const double value = left - right;
            const double errorBound = 16 * std::numeric_limits<double>::epsilon() * (std::abs(left) + std::abs(right));
            int sign = 0;
            if (std::abs(value) > errorBound)
            {
                sign = value > 0 ? 1 : -1;
            }
            else
            {
                // UV と texel 中心は float で正確に表せるため、各積は double に正確に収まる。
                const double terms[] = {edge.Start.X * edge.End.Y, -edge.Start.Y * edge.End.X,
                                        edge.End.X * point.Y, -edge.End.Y * point.X,
                                        point.X * edge.Start.Y, -point.Y * edge.Start.X};
                sign = ExactSumSign(terms);
            }
            return edge.bReversed ? -sign : sign;
        }

        bool IsInside(const UvEdge& edge, UvPoint point)
        {
            const int sign = EdgeSign(edge, point);
            return sign > 0 || (sign == 0 && edge.bInclusive);
        }

        void RasterizeTriangle(UvPoint a, UvPoint b, UvPoint c,
                               Core::Container::VariableArray<uint8_t>& coverage, ModelAnalysisResult& result)
        {
            if (!std::isfinite(a.X) || !std::isfinite(a.Y) || !std::isfinite(b.X) ||
                !std::isfinite(b.Y) || !std::isfinite(c.X) || !std::isfinite(c.Y))
            {
                return;
            }

            const int areaSign = EdgeSign(MakeEdge(a, b), c);
            if (areaSign == 0)
            {
                return;
            }
            if (areaSign < 0)
            {
                std::swap(b, c);
            }

            const double minX = std::clamp(std::min({a.X, b.X, c.X}), 0.0, 1.0);
            const double maxX = std::clamp(std::max({a.X, b.X, c.X}), 0.0, 1.0);
            const double minY = std::clamp(std::min({a.Y, b.Y, c.Y}), 0.0, 1.0);
            const double maxY = std::clamp(std::max({a.Y, b.Y, c.Y}), 0.0, 1.0);
            constexpr double rasterSize = static_cast<double>(ModelAnalysisUvRasterSize);
            const int firstX = std::max(0, static_cast<int>(std::ceil(minX * rasterSize - 0.5)));
            const int lastX = std::min(static_cast<int>(ModelAnalysisUvRasterSize) - 1,
                                       static_cast<int>(std::floor(maxX * rasterSize - 0.5)));
            const int firstY = std::max(0, static_cast<int>(std::ceil(minY * rasterSize - 0.5)));
            const int lastY = std::min(static_cast<int>(ModelAnalysisUvRasterSize) - 1,
                                       static_cast<int>(std::floor(maxY * rasterSize - 0.5)));
            const UvEdge edges[] = {MakeEdge(a, b), MakeEdge(b, c), MakeEdge(c, a)};
            for (int y = firstY; y <= lastY; ++y)
            {
                for (int x = firstX; x <= lastX; ++x)
                {
                    const UvPoint center = {(static_cast<double>(x) + 0.5) / rasterSize,
                                            (static_cast<double>(y) + 0.5) / rasterSize};
                    if (!IsInside(edges[0], center) || !IsInside(edges[1], center) || !IsInside(edges[2], center))
                    {
                        continue;
                    }
                    uint8_t& count = coverage[static_cast<size_t>(y) * ModelAnalysisUvRasterSize + x];
                    if (count == 0)
                    {
                        ++result.UvCoveredTexels;
                        count = 1;
                    }
                    else if (count == 1)
                    {
                        ++result.UvOverlappedTexels;
                        count = 2;
                    }
                }
            }
        }

        bool ValidateInput(const ModelAnalysisInput& input, Core::Container::AnsiString& error)
        {
            if ((!input.Positions.empty() && !input.Positions.data()) ||
                (!input.Normals.empty() && !input.Normals.data()) ||
                (!input.TexCoords.empty() && !input.TexCoords.data()) ||
                (!input.Indices.empty() && !input.Indices.data()) ||
                (!input.Joints.empty() && !input.Joints.data()) ||
                (!input.Weights.empty() && !input.Weights.data()))
            {
                error = "空でない配列のデータがありません";
                return false;
            }
            if (input.Positions.size() % 3 != 0 || input.Indices.size() % 3 != 0)
            {
                error = "位置またはインデックスの配列長が不正です";
                return false;
            }
            const size_t vertexCount = input.Positions.size() / 3;
            if ((!input.Normals.empty() && input.Normals.size() != input.Positions.size()) ||
                (!input.TexCoords.empty() && input.TexCoords.size() != vertexCount * 2))
            {
                error = "法線または UV の配列長が頂点数と一致しません";
                return false;
            }
            if (!input.Joints.empty() || !input.Weights.empty())
            {
                if (input.InfluencesPerVertex == 0 ||
                    vertexCount > std::numeric_limits<size_t>::max() / input.InfluencesPerVertex ||
                    input.Joints.size() != vertexCount * input.InfluencesPerVertex ||
                    input.Weights.size() != vertexCount * input.InfluencesPerVertex)
                {
                    error = "ジョイントまたは重みの配列長が頂点数と一致しません";
                    return false;
                }
            }
            for (size_t i = 0; i < input.Indices.size(); ++i)
            {
                if (input.Indices[i] >= vertexCount)
                {
                    error = "頂点インデックスが範囲外です";
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool AnalyzeModelGeometry(const ModelAnalysisInput& input, ModelAnalysisResult& out,
                              Core::Container::AnsiString& error)
    {
        if (!ValidateInput(input, error))
        {
            return false;
        }

        ModelAnalysisResult result;
        const size_t vertexCount = input.Positions.size() / 3;
        result.VertexCount = vertexCount;
        result.TriangleCount = input.Indices.size() / 3;
        result.bHasTexCoords = !input.TexCoords.empty();
        result.bHasInfluences = !input.Joints.empty();

        for (size_t vertex = 0; vertex < vertexCount; ++vertex)
        {
            if (!input.Normals.empty())
            {
                const double x = input.Normals[vertex * 3];
                const double y = input.Normals[vertex * 3 + 1];
                const double z = input.Normals[vertex * 3 + 2];
                const double length = std::sqrt(x * x + y * y + z * z);
                if (!std::isfinite(length) || std::abs(length - 1) > ModelAnalysisNormalLengthTolerance)
                {
                    ++result.InvalidNormalVertices;
                }
            }
            if (result.bHasTexCoords)
            {
                const double u = input.TexCoords[vertex * 2];
                const double v = input.TexCoords[vertex * 2 + 1];
                if (!std::isfinite(u) || !std::isfinite(v) || u < 0 || u > 1 || v < 0 || v > 1)
                {
                    ++result.UvOutOfRangeVertices;
                }
            }
            if (result.bHasInfluences)
            {
                double sum = 0;
                bool bHasPositiveWeight = false;
                bool bHasNonFiniteWeight = false;
                for (size_t influence = 0; influence < input.InfluencesPerVertex; ++influence)
                {
                    const double weight = input.Weights[vertex * input.InfluencesPerVertex + influence];
                    bHasPositiveWeight = bHasPositiveWeight || weight > 0;
                    if (!std::isfinite(weight))
                    {
                        bHasNonFiniteWeight = true;
                        continue;
                    }
                    sum += weight;
                    const double quantized = std::round(std::clamp(weight, 0.0, 1.0) * 255.0) / 255.0;
                    result.MaxWeightQuantizationError =
                        std::max(result.MaxWeightQuantizationError, std::abs(weight - quantized));
                }
                if (!bHasPositiveWeight)
                {
                    ++result.ZeroInfluenceVertices;
                }
                else if (bHasNonFiniteWeight || std::abs(sum - 1) > ModelAnalysisWeightSumTolerance)
                {
                    ++result.WeightSumOffVertices;
                }
            }
        }

        Core::Container::VariableArray<uint8_t> coverage;
        if (result.bHasTexCoords && !input.Indices.empty())
        {
            coverage.resize(static_cast<size_t>(ModelAnalysisUvRasterSize) * ModelAnalysisUvRasterSize, 0);
        }
        for (size_t triangle = 0; triangle < input.Indices.size(); triangle += 3)
        {
            const size_t a = input.Indices[triangle];
            const size_t b = input.Indices[triangle + 1];
            const size_t c = input.Indices[triangle + 2];
            const double abX = static_cast<double>(input.Positions[b * 3]) - input.Positions[a * 3];
            const double abY = static_cast<double>(input.Positions[b * 3 + 1]) - input.Positions[a * 3 + 1];
            const double abZ = static_cast<double>(input.Positions[b * 3 + 2]) - input.Positions[a * 3 + 2];
            const double acX = static_cast<double>(input.Positions[c * 3]) - input.Positions[a * 3];
            const double acY = static_cast<double>(input.Positions[c * 3 + 1]) - input.Positions[a * 3 + 1];
            const double acZ = static_cast<double>(input.Positions[c * 3 + 2]) - input.Positions[a * 3 + 2];
            const double crossX = abY * acZ - abZ * acY;
            const double crossY = abZ * acX - abX * acZ;
            const double crossZ = abX * acY - abY * acX;
            const double length = std::sqrt(crossX * crossX + crossY * crossY + crossZ * crossZ);
            if (!std::isfinite(length) || length == 0)
            {
                ++result.ZeroAreaTriangles;
            }
            if (result.bHasTexCoords)
            {
                const UvPoint uvA = {input.TexCoords[a * 2], input.TexCoords[a * 2 + 1]};
                const UvPoint uvB = {input.TexCoords[b * 2], input.TexCoords[b * 2 + 1]};
                const UvPoint uvC = {input.TexCoords[c * 2], input.TexCoords[c * 2 + 1]};
                RasterizeTriangle(uvA, uvB, uvC, coverage, result);
            }
        }
        if (result.UvCoveredTexels != 0)
        {
            result.UvOverlapRatio = static_cast<double>(result.UvOverlappedTexels) / result.UvCoveredTexels;
        }
        error.clear();
        out = result;
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

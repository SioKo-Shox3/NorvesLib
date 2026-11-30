// 変換後の静的メッシュから接線を導出し、glTF の属性を 16B の拡張頂点にまとめる。
#include "Resource/VertexTangentGeneration.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>

namespace NorvesLib::Core::AssetImport
{
    namespace
    {
        struct TangentSums
        {
            double Tangent[3] = {};
            double Bitangent[3] = {};
            double Magnitude = 0.0;
        };

        struct ImportTangentTransform
        {
            size_t SourceAxis[3];
            float DirectionSign[3];
            bool bFlipW;
        };

        /** @brief 取り込みの回転・鏡映と UV 反転を接線の成分の対応にまとめる。 */
        bool BuildImportTangentTransform(const ImportSettings& settings, ImportTangentTransform& outTransform)
        {
            const auto up = static_cast<uint8_t>(settings.Up);
            const auto forward = static_cast<uint8_t>(settings.Forward);
            if (up / 2 >= 3 || forward / 2 >= 3)
            {
                return false;
            }

            // ImportTransform.cpp の BuildRotation と同じ行列を組み立てる。
            float rotation[3][3] = {};
            rotation[1][up / 2] = up % 2 == 0 ? 1.0f : -1.0f;
            rotation[2][forward / 2] = forward % 2 == 0 ? 1.0f : -1.0f;
            const auto& u = rotation[1];
            const auto& f = rotation[2];
            rotation[0][0] = u[1] * f[2] - u[2] * f[1];
            rotation[0][1] = u[2] * f[0] - u[0] * f[2];
            rotation[0][2] = u[0] * f[1] - u[1] * f[0];
            if (settings.bMirrorX)
            {
                for (float& value : rotation[0])
                {
                    value = -value;
                }
            }

            const float uvSign = settings.bFlipU ? -1.0f : 1.0f;
            for (size_t row = 0; row < 3; ++row)
            {
                size_t column = 0;
                while (column < 3 && rotation[row][column] == 0.0f)
                {
                    ++column;
                }
                if (column == 3)
                {
                    return false;
                }
                outTransform.SourceAxis[row] = column;
                outTransform.DirectionSign[row] = rotation[row][column] * uvSign;
            }

            // MirrorX は行列式を負にして接線空間を裏返す。FlipU は接線だけ、FlipV は従法線だけを逆にする。
            // いずれも cross(N, T) * w を変換後の従法線にそろえるため w を反転する。
            outTransform.bFlipW = (settings.bMirrorX != settings.bFlipU) != settings.bFlipV;
            return true;
        }

        /** @brief 頂点のフィールド全体がストライド内に収まるか調べる。 */
        bool HasVertexField(size_t offset, size_t size, size_t stride)
        {
            return offset <= stride && size <= stride - offset;
        }

        /** @brief ストライドを超えるフィールドに依存する属性名を返す。 */
        const char* FindInvalidLayoutAttribute(const ImportVertexLayout& layout)
        {
            if (!HasVertexField(layout.PositionOffset, 3 * sizeof(float), layout.Stride) ||
                !HasVertexField(layout.NormalOffset, 3 * sizeof(float), layout.Stride))
            {
                return "TANGENT";
            }
            if (!HasVertexField(layout.TexCoordOffset, 2 * sizeof(float), layout.Stride))
            {
                return "TEXCOORD_0";
            }
            return nullptr;
        }

        /** @brief 属性名と 0 始まりの頂点番号を添えて、拡張頂点を作れない理由を返す。 */
        bool FailVertexExtra(const char* attribute, size_t vertexIndex, const char* reason,
                             Container::AnsiString& outError)
        {
            char indexText[std::numeric_limits<size_t>::digits10 + 1];
            const auto conversion = std::to_chars(indexText, indexText + sizeof(indexText), vertexIndex);
            outError = attribute;
            outError += "（頂点 ";
            outError.append(indexText, static_cast<size_t>(conversion.ptr - indexText));
            outError += "）";
            outError += reason;
            return false;
        }

        /** @brief 属性が空か、全頂点分の成分を持つことを確かめる。 */
        bool ValidateAttributeSize(Container::Span<const float> values, size_t components, size_t vertexCount,
                                   const char* attribute, Container::AnsiString& outError)
        {
            const size_t completeVertices = values.size() / components;
            if (values.empty() || (completeVertices == vertexCount && values.size() % components == 0))
            {
                return true;
            }
            return FailVertexExtra(attribute, std::min(completeVertices, vertexCount),
                                   "の個数が頂点数と違う", outError);
        }

        /** @brief 3 成分の倍精度ベクトルの内積を求める。 */
        double Dot(const double (&left)[3], const double (&right)[3])
        {
            return left[0] * right[0] + left[1] * right[1] + left[2] * right[2];
        }

        /** @brief 有限で指定の長さを超えるベクトルを単位長にする。 */
        bool Normalize(double (&value)[3], double minLength)
        {
            const double length = std::sqrt(Dot(value, value));
            if (!std::isfinite(length) || length <= minLength)
            {
                return false;
            }
            for (double& component : value)
            {
                component /= length;
            }
            return true;
        }

        /** @brief 三角形の位置の UV 偏微分を 3 頂点の累積値に加える。 */
        void AccumulateTriangle(Container::Span<const uint8_t> vertexBytes, const ImportVertexLayout& layout,
                                const uint32_t (&triangle)[3], Container::VariableArray<TangentSums>& sums)
        {
            float positions[3][3];
            float texCoords[3][2];
            for (size_t corner = 0; corner < 3; ++corner)
            {
                const uint8_t* vertex = vertexBytes.data() + triangle[corner] * layout.Stride;
                std::memcpy(positions[corner], vertex + layout.PositionOffset, sizeof(positions[corner]));
                std::memcpy(texCoords[corner], vertex + layout.TexCoordOffset, sizeof(texCoords[corner]));
            }

            const double du1 = static_cast<double>(texCoords[1][0]) - texCoords[0][0];
            const double dv1 = static_cast<double>(texCoords[1][1]) - texCoords[0][1];
            const double du2 = static_cast<double>(texCoords[2][0]) - texCoords[0][0];
            const double dv2 = static_cast<double>(texCoords[2][1]) - texCoords[0][1];
            const double product1 = du1 * dv2;
            const double product2 = du2 * dv1;
            const double determinant = product1 - product2;
            const double tolerance = 1e-12 * (std::abs(product1) + std::abs(product2));
            if (!std::isfinite(determinant) || std::abs(determinant) <= tolerance)
            {
                return;
            }

            TangentSums directions;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const double edge1 = static_cast<double>(positions[1][axis]) - positions[0][axis];
                const double edge2 = static_cast<double>(positions[2][axis]) - positions[0][axis];
                directions.Tangent[axis] = (edge1 * dv2 - edge2 * dv1) / determinant;
                directions.Bitangent[axis] = (edge2 * du1 - edge1 * du2) / determinant;
                if (!std::isfinite(directions.Tangent[axis]) || !std::isfinite(directions.Bitangent[axis]))
                {
                    return;
                }
            }

            const double magnitude = std::hypot(directions.Tangent[0], directions.Tangent[1], directions.Tangent[2]);
            for (uint32_t index : triangle)
            {
                sums[index].Magnitude += magnitude;
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    sums[index].Tangent[axis] += directions.Tangent[axis];
                    sums[index].Bitangent[axis] += directions.Bitangent[axis];
                }
            }
        }

        /** @brief 累積接線を法線に直交化し、v が減る方向の従法線を表す符号を記録する。 */
        void StoreGeneratedTangent(const uint8_t* normalBytes, const TangentSums& sums, float* outTangent)
        {
            float storedNormal[3];
            std::memcpy(storedNormal, normalBytes, sizeof(storedNormal));
            double normal[3] = {storedNormal[0], storedNormal[1], storedNormal[2]};
            if (!Normalize(normal, 0.0))
            {
                return;
            }

            double tangent[3];
            const double projection = Dot(normal, sums.Tangent);
            for (size_t axis = 0; axis < 3; ++axis)
            {
                tangent[axis] = sums.Tangent[axis] - normal[axis] * projection;
            }
            const double length = std::sqrt(Dot(tangent, tangent));
            if (!(sums.Magnitude > 0.0) || !std::isfinite(sums.Magnitude) ||
                !std::isfinite(length) || length <= 1e-6 * sums.Magnitude)
            {
                return;
            }
            for (double& component : tangent)
            {
                component /= length;
            }

            const double cross[3] = {
                normal[1] * tangent[2] - normal[2] * tangent[1],
                normal[2] * tangent[0] - normal[0] * tangent[2],
                normal[0] * tangent[1] - normal[1] * tangent[0],
            };
            for (size_t axis = 0; axis < 3; ++axis)
            {
                outTangent[axis] = static_cast<float>(tangent[axis]);
            }
            outTangent[3] = Dot(cross, sums.Bitangent) > 0.0 ? -1.0f : 1.0f;
        }

        /** @brief 読み込んだ接線を検証し、単位長の xyz と ±1 の w にそろえる。 */
        bool ReadImportTangent(const float* source, size_t vertexIndex, float (&tangent)[4],
                               Container::AnsiString& outError)
        {
            for (size_t component = 0; component < 4; ++component)
            {
                if (!std::isfinite(source[component]))
                {
                    return FailVertexExtra("TANGENT", vertexIndex, "に非有限の成分がある", outError);
                }
            }

            double direction[3] = {source[0], source[1], source[2]};
            if (!Normalize(direction, 1e-6))
            {
                return FailVertexExtra("TANGENT", vertexIndex, "の xyz の長さが 1e-6 以下", outError);
            }
            if (std::abs(std::abs(static_cast<double>(source[3])) - 1.0) > 1e-3)
            {
                return FailVertexExtra("TANGENT", vertexIndex, "の w の絶対値が 1 から 1e-3 を超えて離れている",
                                       outError);
            }

            for (size_t axis = 0; axis < 3; ++axis)
            {
                tangent[axis] = static_cast<float>(direction[axis]);
            }
            tangent[3] = source[3] < 0.0f ? -1.0f : 1.0f;
            return true;
        }

        /** @brief 頂点色を検証し、属性が無ければ白を返す。 */
        bool ReadColor(const VertexExtraInput& input, size_t vertexIndex, float (&color)[4],
                       Container::AnsiString& outError)
        {
            for (size_t component = 0; component < 4; ++component)
            {
                const float value = input.Colors.empty() ? 1.0f : input.Colors[vertexIndex * 4 + component];
                if (!std::isfinite(value) || value < 0.0f || value > 1.0f)
                {
                    return FailVertexExtra("COLOR_0", vertexIndex, "に有限な [0, 1] の範囲外の成分がある", outError);
                }
                color[component] = value;
            }
            return true;
        }

        /** @brief UV が有限かつ半精度の範囲内か調べる。 */
        bool IsHalfUv(double value)
        {
            return std::isfinite(value) && std::abs(value) <= Math::HalfMax;
        }

        /** @brief 第 2 UV を検証して反転する。属性が無ければ変換済みの UV0 を読む。 */
        bool ReadTexCoord1(const VertexExtraInput& input, size_t vertexIndex, float (&texCoord)[2],
                           Container::AnsiString& outError)
        {
            if (input.TexCoords1.empty())
            {
                const uint8_t* vertex = input.VertexBytes.data() + vertexIndex * input.Layout.Stride;
                std::memcpy(texCoord, vertex + input.Layout.TexCoordOffset, sizeof(texCoord));
                if (!IsHalfUv(texCoord[0]) || !IsHalfUv(texCoord[1]))
                {
                    return FailVertexExtra("TEXCOORD_0", vertexIndex,
                                           "が half の範囲を超え TEXCOORD_1 の既定値に使えない", outError);
                }
                return true;
            }

            const float* source = input.TexCoords1.data() + vertexIndex * 2;
            if (!IsHalfUv(source[0]) || !IsHalfUv(source[1]))
            {
                return FailVertexExtra("TEXCOORD_1", vertexIndex, "に有限な half の範囲外の成分がある", outError);
            }

            const double u = input.Import && input.Import->bFlipU ? 1.0 - static_cast<double>(source[0]) : source[0];
            const double v = input.Import && input.Import->bFlipV ? 1.0 - static_cast<double>(source[1]) : source[1];
            if (!IsHalfUv(u) || !IsHalfUv(v))
            {
                return FailVertexExtra("TEXCOORD_1", vertexIndex, "の反転後の成分が half の範囲を超える", outError);
            }
            texCoord[0] = static_cast<float>(u);
            texCoord[1] = static_cast<float>(v);
            return true;
        }
    } // namespace

    /** @brief 索引付き三角形の UV 勾配から頂点接線と符号を生成する。 */
    void GenerateVertexTangents(Container::Span<const uint8_t> vertexBytes, size_t vertexCount,
                                const ImportVertexLayout& layout, Container::Span<const uint32_t> indices,
                                Container::VariableArray<float>& outTangents)
    {
        Container::VariableArray<float> tangents;
        if (vertexCount <= tangents.max_size() / 4)
        {
            tangents.resize(vertexCount * 4, 0.0f);
        }
        if (tangents.empty() || FindInvalidLayoutAttribute(layout) || vertexCount > vertexBytes.size() / layout.Stride)
        {
            outTangents.swap(tangents);
            return;
        }

        Container::VariableArray<TangentSums> sums(vertexCount);
        const size_t triangleCount = indices.size() / 3;
        for (size_t triangleIndex = 0; triangleIndex < triangleCount; ++triangleIndex)
        {
            const size_t first = triangleIndex * 3;
            const uint32_t triangle[3] = {indices[first], indices[first + 1], indices[first + 2]};
            if (triangle[0] < vertexCount && triangle[1] < vertexCount && triangle[2] < vertexCount)
            {
                AccumulateTriangle(vertexBytes, layout, triangle, sums);
            }
        }

        for (size_t vertexIndex = 0; vertexIndex < vertexCount; ++vertexIndex)
        {
            const uint8_t* vertex = vertexBytes.data() + vertexIndex * layout.Stride;
            StoreGeneratedTangent(vertex + layout.NormalOffset, sums[vertexIndex], tangents.data() + vertexIndex * 4);
        }
        outTangents.swap(tangents);
    }

    /** @brief 検証済みの属性と既定値を組み合わせ、成功時にだけ拡張頂点を置き換える。 */
    bool BuildMeshVertexExtras(const VertexExtraInput& input,
                               Container::VariableArray<Rendering::MeshVertexExtra>& outExtras,
                               Container::AnsiString& outError)
    {
        if (const char* invalidAttribute = FindInvalidLayoutAttribute(input.Layout))
        {
            return FailVertexExtra(invalidAttribute, 0, "の頂点レイアウトがストライドの範囲を超える", outError);
        }
        const size_t availableVertices = input.VertexBytes.size() / input.Layout.Stride;
        if (availableVertices < input.VertexCount)
        {
            return FailVertexExtra("TEXCOORD_0", availableVertices, "を含む頂点のバイト列が不足している", outError);
        }
        if (!ValidateAttributeSize(input.Tangents, 4, input.VertexCount, "TANGENT", outError) ||
            !ValidateAttributeSize(input.Colors, 4, input.VertexCount, "COLOR_0", outError) ||
            !ValidateAttributeSize(input.TexCoords1, 2, input.VertexCount, "TEXCOORD_1", outError))
        {
            return false;
        }
        const bool bHasNodeTransform = !input.NodeMatrix.empty();
        if (bHasNodeTransform)
        {
            if (input.NodeMatrix.size() != 16)
            {
                return FailVertexExtra("TANGENT", 0, "の node の変換行列の要素数が 16 ではない", outError);
            }
            for (double component : input.NodeMatrix)
            {
                if (!std::isfinite(component))
                {
                    return FailVertexExtra("TANGENT", 0, "の node の変換行列に非有限の要素がある", outError);
                }
            }
            if (!std::isfinite(input.NodeDeterminant) || input.NodeDeterminant == 0.0)
            {
                return FailVertexExtra("TANGENT", 0, "の node の行列式が非有限または 0", outError);
            }
        }
        if (input.Tangents.empty() && input.Colors.empty() && input.TexCoords1.empty() &&
            !input.bMaterialHasNormalTexture)
        {
            outExtras.clear();
            outError.clear();
            return true;
        }

        const bool bUseImportTangents = !input.Tangents.empty();
        ImportTangentTransform importTransform = {};
        const bool bValidImportTransform = !bUseImportTangents || !input.Import ||
            BuildImportTangentTransform(*input.Import, importTransform);

        double frobenius = 0.0;
        if (bUseImportTangents && bHasNodeTransform)
        {
            const auto& matrix = input.NodeMatrix;
            frobenius = std::hypot(std::hypot(matrix[0], matrix[1], matrix[2]),
                                   std::hypot(matrix[4], matrix[5], matrix[6]),
                                   std::hypot(matrix[8], matrix[9], matrix[10]));
        }

        Container::VariableArray<float> generatedTangents;
        if (!bUseImportTangents && input.bMaterialHasNormalTexture)
        {
            GenerateVertexTangents(input.VertexBytes, input.VertexCount, input.Layout, input.Indices, generatedTangents);
        }

        Container::VariableArray<Rendering::MeshVertexExtra> extras;
        extras.reserve(input.VertexCount);
        for (size_t vertexIndex = 0; vertexIndex < input.VertexCount; ++vertexIndex)
        {
            float tangent[4] = {};
            if (bUseImportTangents)
            {
                if (!ReadImportTangent(input.Tangents.data() + vertexIndex * 4, vertexIndex, tangent, outError))
                {
                    return false;
                }
                if (bHasNodeTransform)
                {
                    double direction[3];
                    for (size_t row = 0; row < 3; ++row)
                    {
                        direction[row] = input.NodeMatrix[row] * tangent[0] +
                                         input.NodeMatrix[4 + row] * tangent[1] +
                                         input.NodeMatrix[8 + row] * tangent[2];
                    }
                    const double length = std::hypot(direction[0], direction[1], direction[2]);
                    if (!std::isfinite(length) || length <= 1e-12 * frobenius)
                    {
                        return FailVertexExtra("TANGENT", vertexIndex, "の node の変換の後の長さが 0", outError);
                    }
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        tangent[axis] = static_cast<float>(direction[axis] / length);
                    }
                    if (input.NodeDeterminant < 0.0)
                    {
                        tangent[3] = -tangent[3];
                    }
                }
                if (input.Import)
                {
                    if (!bValidImportTransform)
                    {
                        return FailVertexExtra("TANGENT", vertexIndex, "の import の向きの設定が回転にならない", outError);
                    }
                    const float direction[3] = {tangent[0], tangent[1], tangent[2]};
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        tangent[axis] = importTransform.DirectionSign[axis] * direction[importTransform.SourceAxis[axis]];
                    }
                    if (importTransform.bFlipW)
                    {
                        tangent[3] = -tangent[3];
                    }
                }
            }
            else if (!generatedTangents.empty())
            {
                std::memcpy(tangent, generatedTangents.data() + vertexIndex * 4, sizeof(tangent));
            }

            float color[4];
            float texCoord[2];
            if (!ReadColor(input, vertexIndex, color, outError) || !ReadTexCoord1(input, vertexIndex, texCoord, outError))
            {
                return false;
            }
            extras.push_back(Rendering::EncodeMeshVertexExtra(tangent, color, texCoord));
        }

        outExtras.swap(extras);
        outError.clear();
        return true;
    }
} // namespace NorvesLib::Core::AssetImport


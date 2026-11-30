// 静的メッシュ取り込みの両経路で接線の生成と拡張頂点の組み立てを共有する。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Rendering/MeshVertexExtra.h"
#include "Resource/ImportTransform.h"

namespace NorvesLib::Core::AssetImport
{
    /** @brief UV 勾配を頂点へ累積し、法線に対して直交化した接線 xyz と符号 w を返す。
     * 退化した UV の三角形は累積から除く。接線を生成できない頂点は全成分が 0 になる。
     * 退化と打ち消しは入力の大きさに対する相対値で判定する。
     * 頂点ごとに 4 要素で出力を置き換える。MikkTSpace との互換性はない。
     */
    void GenerateVertexTangents(Container::Span<const uint8_t> vertexBytes, size_t vertexCount,
                                const ImportVertexLayout& layout, Container::Span<const uint32_t> indices,
                                Container::VariableArray<float>& outTangents);

    struct VertexExtraInput
    {
        size_t VertexCount = 0;
        // glTF から復元した float 属性。欠落属性は空で、接線は 4 成分、色は A を補った RGBA、UV は 2 成分。
        Container::Span<const float> Tangents;
        Container::Span<const float> Colors;
        Container::Span<const float> TexCoords1;
        // 取り込みの変換後の位置・法線・UV0 と索引。
        Container::Span<const uint8_t> VertexBytes;
        ImportVertexLayout Layout;
        Container::Span<const uint32_t> Indices;
        bool bMaterialHasNormalTexture = false;
        /** @brief 読み込んだ接線に sidecar の回転・MirrorX・UV の反転を適用する設定。 */
        const ImportSettings* Import = nullptr;
        // 位置・法線に焼いた node と同じ変換。空なら適用せず、指定時は glTF と同じ列優先の 4x4。
        // 読み込んだ TANGENT の xyz に左上 3x3 を掛けて正規化し、
        // 鏡映で接線空間の向きが裏返るため、行列式が負なら w を反転する。
        Container::Span<const double> NodeMatrix;
        double NodeDeterminant = 1.0;
    };

    /** @brief 属性を検証して拡張頂点を組み立てる。
     * 読み込んだ接線には、指定された node の変換、sidecar の回転・MirrorX・UV の反転を順に適用して符号化する。
     * 属性と法線テクスチャがすべて無ければ空にする。失敗時は理由を outError に入れ、outExtras を保持する。
     */
    [[nodiscard]] bool BuildMeshVertexExtras(const VertexExtraInput& input,
                                             Container::VariableArray<Rendering::MeshVertexExtra>& outExtras,
                                             Container::AnsiString& outError);
} // namespace NorvesLib::Core::AssetImport


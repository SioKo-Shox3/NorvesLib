// 静的メッシュの第 2 頂点ストリームに接線・頂点カラー・第 2 UV を格納する。
#pragma once

#include "Math/HalfFloat.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace NorvesLib::Core::Rendering
{
    // 第 1 ストリームの Mesh3DVertex (32B) に追加する 16B の頂点データ。
    struct MeshVertexExtra
    {
        // half4。xyz は単位接線、w は ±1。従法線は cross(法線, 接線) * w。全成分が 0 なら接線なし。
        uint16_t Tangent[4] = {};
        uint8_t Color0[4] = {255, 255, 255, 255}; // リニアの RGBA8 UNORM
        uint16_t TexCoord1[2] = {};              // half2
    };

    inline constexpr size_t MeshVertexExtraSize = 16;

    namespace MeshVertexExtraOffset
    {
        inline constexpr size_t Tangent = 0;
        inline constexpr size_t Color0 = 8;
        inline constexpr size_t TexCoord1 = 12;
    } // namespace MeshVertexExtraOffset

    static_assert(sizeof(MeshVertexExtra) == MeshVertexExtraSize);
    static_assert(offsetof(MeshVertexExtra, Tangent) == MeshVertexExtraOffset::Tangent);
    static_assert(offsetof(MeshVertexExtra, Color0) == MeshVertexExtraOffset::Color0);
    static_assert(offsetof(MeshVertexExtra, TexCoord1) == MeshVertexExtraOffset::TexCoord1);
    static_assert(std::is_standard_layout_v<MeshVertexExtra>);
    static_assert(std::is_trivially_copyable_v<MeshVertexExtra>);

    /**
     * @brief 接線・頂点カラー・第 2 UV を第 2 頂点ストリームの形式に符号化する。
     * 入力値の検査と接線の w の丸めは、属性を組み立てる呼び出し側が行う。
     */
    [[nodiscard]] inline MeshVertexExtra EncodeMeshVertexExtra(
        const float (&tangent)[4], const float (&color)[4], const float (&texCoord1)[2]) noexcept
    {
        MeshVertexExtra encoded;

        // 頂点の溶接でビット列を比較できるよう、接線と UV の -0 を +0 にそろえる。
        for (size_t i = 0; i < 4; ++i)
        {
            encoded.Tangent[i] = Math::FloatToHalfRne(tangent[i] + 0.0f);
        }
        for (size_t i = 0; i < 4; ++i)
        {
            const float c = color[i] < 0.0f ? 0.0f : (color[i] > 1.0f ? 1.0f : color[i]);
            encoded.Color0[i] = static_cast<uint8_t>(c * 255.0f + 0.5f);
        }
        for (size_t i = 0; i < 2; ++i)
        {
            encoded.TexCoord1[i] = Math::FloatToHalfRne(texCoord1[i] + 0.0f);
        }
        return encoded;
    }
} // namespace NorvesLib::Core::Rendering

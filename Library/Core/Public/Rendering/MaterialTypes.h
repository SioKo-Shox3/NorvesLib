#pragma once

#include "RenderTypes.h"
#include "Rendering/FurTypes.h"
#include "Rendering/ShadingModelIds.h"
#include "Container/Containers.h"
#include <cmath>
#include <cstdint>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    using GBufferProgramId = uint32_t;
    constexpr GBufferProgramId kStandardGBufferProgramId = 0;

    /** @brief 名前からプログラム ID を求める。空または null は標準を表す。 */
    GBufferProgramId MakeGBufferProgramId(const char* name);

    // ========================================
    // シェーダー関連型
    // ========================================

    /**
     * @brief シェーダーステージ
     */
    enum class ShaderStage : uint8_t
    {
        Vertex,
        Pixel,
        Geometry,
        Hull,
        Domain,
        Compute,
        Count
    };

    /**
     * @brief シェーダーパラメータタイプ
     */
    enum class ShaderParameterType : uint8_t
    {
        Float,
        Float2,
        Float3,
        Float4,
        Int,
        Int2,
        Int3,
        Int4,
        Matrix3x3,
        Matrix4x4,
        Texture2D,
        TextureCube,
        Sampler,
        ConstantBuffer,
        StructuredBuffer
    };

    // ========================================
    // テクスチャ関連型
    // ========================================

    /**
     * @brief テクスチャタイプ
     */
    enum class TextureType : uint8_t
    {
        Texture2D,
        Texture3D,
        TextureCube,
        Texture2DArray
    };

    /**
     * @brief テクスチャ使用目的
     */
    enum class TextureUsage : uint8_t
    {
        Diffuse,   // ディフューズ/アルベド
        Normal,    // 法線マップ
        Metallic,  // メタリック
        Roughness, // ラフネス
        AO,        // アンビエントオクルージョン
        Emissive,  // エミッシブ
        Height,    // ハイトマップ
        Opacity,   // 不透明度
        Custom     // カスタム用途
    };

    /**
     * @brief テクスチャスロット定義
     */
    struct TextureSlot
    {
        Container::String Name;
        TextureUsage Usage = TextureUsage::Custom;
        TextureHandle Texture;
        SamplerHandle Sampler;

        TextureSlot() = default;

        TextureSlot(const Container::String &name, TextureUsage usage)
            : Name(name), Usage(usage)
        {
        }
    };

    // ========================================
    // マテリアルパラメータ
    // ========================================

    /**
     * @brief マテリアルパラメータ値
     *
     * 型安全なパラメータ値を表現するためのユニオン構造体
     */
    struct MaterialParameterValue
    {
        ShaderParameterType Type = ShaderParameterType::Float;

        union
        {
            float FloatValue;
            float Float2Value[2];
            float Float3Value[3];
            float Float4Value[4];
            int32_t IntValue;
            int32_t Int2Value[2];
            int32_t Int3Value[3];
            int32_t Int4Value[4];
            float Matrix3x3Value[9];
            float Matrix4x4Value[16];
        };

        MaterialParameterValue() : FloatValue(0.0f) {}

        static MaterialParameterValue CreateFloat(float value)
        {
            MaterialParameterValue param;
            param.Type = ShaderParameterType::Float;
            param.FloatValue = value;
            return param;
        }

        static MaterialParameterValue CreateFloat2(float x, float y)
        {
            MaterialParameterValue param;
            param.Type = ShaderParameterType::Float2;
            param.Float2Value[0] = x;
            param.Float2Value[1] = y;
            return param;
        }

        static MaterialParameterValue CreateFloat3(float x, float y, float z)
        {
            MaterialParameterValue param;
            param.Type = ShaderParameterType::Float3;
            param.Float3Value[0] = x;
            param.Float3Value[1] = y;
            param.Float3Value[2] = z;
            return param;
        }

        static MaterialParameterValue CreateFloat4(float x, float y, float z, float w)
        {
            MaterialParameterValue param;
            param.Type = ShaderParameterType::Float4;
            param.Float4Value[0] = x;
            param.Float4Value[1] = y;
            param.Float4Value[2] = z;
            param.Float4Value[3] = w;
            return param;
        }

        static MaterialParameterValue CreateInt(int32_t value)
        {
            MaterialParameterValue param;
            param.Type = ShaderParameterType::Int;
            param.IntValue = value;
            return param;
        }
    };

    /**
     * @brief マテリアルパラメータ定義
     */
    struct MaterialParameter
    {
        Container::String Name;
        MaterialParameterValue Value;

        MaterialParameter() = default;

        MaterialParameter(const Container::String &name, const MaterialParameterValue &value)
            : Name(name), Value(value)
        {
        }
    };

    // ========================================
    // ブレンドモード
    // ========================================

    /**
     * @brief ブレンドモード
     */
    enum class BlendMode : uint8_t
    {
        Opaque,      // 不透明
        Masked,      // マスク（アルファテスト）
        Translucent, // 半透明
        Additive,    // 加算合成
        Modulate     // 乗算合成
    };

    /**
     * @brief Blend が Masked のときだけ効く切り抜き方式。
     *
     * Test は coverage < AlphaCutoff で破棄する。
     * Hash は時間で変わるノイズの閾値で破棄し、TAA に積分させる。
     */
    enum class AlphaClipMode : uint8_t
    {
        Test,
        Hash
    };

    /**
     * @brief シェーディングモデル
     */
    enum class ShadingModel : uint8_t
    {
        Unlit,      // ライティングなし
        DefaultLit, // 標準ライティング
        Subsurface, // サブサーフェイススキャッタリング
        ClearCoat,  // クリアコート
        Cloth,      // 布
        Hair,       // 髪
        Eye,        // 目
        Custom,     // カスタム
        Fur,        // 毛皮
        PaleFlat    // 淡い平坦な面
    };

    // CPU の列挙と GBuffer の ID を切り離す唯一の変換。Unlit は当面 DefaultLit に写す。
    constexpr uint32_t ToGBufferShadingModelId(ShadingModel model)
    {
        switch (model)
        {
        case ShadingModel::Fur:
            return GBufferContract::ShadingModelFur;
        case ShadingModel::Eye:
            return GBufferContract::ShadingModelEye;
        case ShadingModel::PaleFlat:
            return GBufferContract::ShadingModelPaleFlat;
        default:
            return GBufferContract::ShadingModelDefaultLit;
        }
    }

    // x = P0（GBuffer の Material.a、8bit）、y = P1（Emissive.a、半精度）、z = 予約、
    // w = 被覆率の乗数（1 = 不変）。負は未指定。
    inline constexpr uint32_t ShadingParamCount = 4u;
    inline constexpr uint32_t ShadingParamP0 = 0u;
    inline constexpr uint32_t ShadingParamP1 = 1u;
    inline constexpr uint32_t ShadingParamReserved = 2u;
    inline constexpr uint32_t ShadingParamCoverageScale = 3u;

    // 負と NaN を未指定にし、1 を超える値を 1 に収める。
    inline float SanitizeShadingParam(float value)
    {
        if (!(value >= 0.0f))
        {
            return -1.0f;
        }
        return value > 1.0f ? 1.0f : value;
    }

    // インスタンス、材質、既定値の順に指定された値を採用する。
    inline float ResolveShadingParam(float instanceValue, float materialValue, uint32_t index)
    {
        if (instanceValue >= 0.0f)
        {
            return instanceValue;
        }
        if (materialValue >= 0.0f)
        {
            return materialValue;
        }
        return index == ShadingParamCoverageScale ? 1.0f : 0.0f;
    }

    /**
     * @brief エミッシブ入力をY=1のchromaticityとnitsへ正規化します。
     *
     * 入力と計算はdoubleで検証し、成功時のみ出力を更新します。
     * 物理の発光（色度×nits）の各チャンネルはfloatで有限であればよい。GBufferへは
     * プリエクスポージャを掛けた値を書くため、RGBA16Fの上限（65504）では制限しない。
     */
    inline bool TryBuildCanonicalEmissive(const float (&inputColor)[3],
                                           float inputLuminanceNits,
                                           float (&outColor)[3],
                                           float &outLuminanceNits)
    {
        const double red = static_cast<double>(inputColor[0]);
        const double green = static_cast<double>(inputColor[1]);
        const double blue = static_cast<double>(inputColor[2]);
        const double luminanceNits = static_cast<double>(inputLuminanceNits);
        if (!std::isfinite(red) || !std::isfinite(green) || !std::isfinite(blue) ||
            !std::isfinite(luminanceNits) || red < 0.0 || green < 0.0 || blue < 0.0 ||
            luminanceNits < 0.0)
        {
            return false;
        }

        if (luminanceNits == 0.0)
        {
            if (red != 0.0 || green != 0.0 || blue != 0.0)
            {
                return false;
            }

            outColor[0] = 0.0f;
            outColor[1] = 0.0f;
            outColor[2] = 0.0f;
            outLuminanceNits = 0.0f;
            return true;
        }

        const double y = 0.2126 * red + 0.7152 * green + 0.0722 * blue;
        if (!std::isfinite(y) || y <= 1.0e-6)
        {
            return false;
        }

        const double normalizedRed = red / y;
        const double normalizedGreen = green / y;
        const double normalizedBlue = blue / y;
        constexpr double MaxPhysicalEmissive = static_cast<double>(std::numeric_limits<float>::max());
        const double physicalRed = normalizedRed * luminanceNits;
        const double physicalGreen = normalizedGreen * luminanceNits;
        const double physicalBlue = normalizedBlue * luminanceNits;
        if (!std::isfinite(normalizedRed) || !std::isfinite(normalizedGreen) ||
            !std::isfinite(normalizedBlue) || !std::isfinite(physicalRed) ||
            !std::isfinite(physicalGreen) || !std::isfinite(physicalBlue) ||
            std::abs(physicalRed) > MaxPhysicalEmissive || std::abs(physicalGreen) > MaxPhysicalEmissive ||
            std::abs(physicalBlue) > MaxPhysicalEmissive)
        {
            return false;
        }

        outColor[0] = static_cast<float>(normalizedRed);
        outColor[1] = static_cast<float>(normalizedGreen);
        outColor[2] = static_cast<float>(normalizedBlue);
        outLuminanceNits = static_cast<float>(luminanceNits);
        return true;
    }

    /// 風の頂点アニメの種類。値は Common/VertexAnimation.glsl の VERTEX_ANIMATION_MODE_* と一致させる。
    enum class VertexAnimationMode : uint8_t
    {
        None = 0,
        Grass = 1,
        Tree = 2
    };

    struct VertexAnimationParams
    {
        VertexAnimationMode Mode = VertexAnimationMode::None;
        float Amplitude = 0.1f;      ///< 高さマスクと風の強さが 1 のときの変位[m]。範囲 [0, 5]。
        float HeightStart = 0.0f;    ///< マスクが 0 になるオブジェクト座標の高さ Y[m]。有限。
        float HeightEnd = 1.0f;      ///< マスクが 1 になる高さ Y[m]。HeightStart + 0.001 以上。
        float FrequencyScale = 1.0f; ///< 揺れの周波数の倍率。範囲 (0, 8]。
        float BranchFactor = 0.3f;   ///< 樹木の枝先の揺れの、幹の揺れに対する比。範囲 [0, 2]。
        float PhaseRandom = 1.0f;    ///< 個体差の位相の強さ。範囲 [0, 1]。
        float Stiffness = 0.5f;      ///< 曲がりにくさ。0 で高さに比例し、1 で上の方だけ曲がる。範囲 [0, 1]。
    };

    /// 非有限値と範囲外の値を既定値へ戻し、高さの範囲を整える。
    inline VertexAnimationParams SanitizeVertexAnimationParams(const VertexAnimationParams& in)
    {
        VertexAnimationParams result;
        if (in.Mode == VertexAnimationMode::Grass || in.Mode == VertexAnimationMode::Tree)
        {
            result.Mode = in.Mode;
        }

        const auto validRangeOrDefault = [](float value, float minimum, float maximum, float fallback)
        {
            return std::isfinite(value) && value >= minimum && value <= maximum ? value : fallback;
        };
        result.Amplitude = validRangeOrDefault(in.Amplitude, 0.0f, 5.0f, result.Amplitude);
        result.HeightStart = std::isfinite(in.HeightStart) ? in.HeightStart : result.HeightStart;
        result.HeightEnd = std::isfinite(in.HeightEnd) ? in.HeightEnd : result.HeightStart + 1.0f;
        if (result.HeightEnd < result.HeightStart + 0.001f)
        {
            result.HeightEnd = result.HeightStart + 0.001f;
        }
        if (std::isfinite(in.FrequencyScale) && in.FrequencyScale > 0.0f && in.FrequencyScale <= 8.0f)
        {
            result.FrequencyScale = in.FrequencyScale;
        }
        result.BranchFactor = validRangeOrDefault(in.BranchFactor, 0.0f, 2.0f, result.BranchFactor);
        result.PhaseRandom = validRangeOrDefault(in.PhaseRandom, 0.0f, 1.0f, result.PhaseRandom);
        result.Stiffness = validRangeOrDefault(in.Stiffness, 0.0f, 1.0f, result.Stiffness);
        return result;
    }

    /// 整えた材質値を頂点アニメの 2 つの vec4 に詰める。無効なら 8 個とも 0。
    inline void PackVertexAnimationMaterialConstants(const VertexAnimationParams& params,
                                                      float outParams0[4], float outParams1[4])
    {
        if (params.Mode == VertexAnimationMode::None)
        {
            for (uint32_t index = 0; index < 4u; ++index)
            {
                outParams0[index] = 0.0f;
                outParams1[index] = 0.0f;
            }
            return;
        }

        outParams0[0] = static_cast<float>(params.Mode);
        outParams0[1] = params.Amplitude;
        outParams0[2] = params.HeightStart;
        outParams0[3] = params.HeightEnd;
        outParams1[0] = params.FrequencyScale;
        outParams1[1] = params.BranchFactor;
        outParams1[2] = params.PhaseRandom;
        outParams1[3] = params.Stiffness;
    }

    /// 頂点アニメで使う風の強さの上限。GLSL 側と一致させる。
    inline constexpr float VertexAnimationMaxWindStrength = 3.0f;

    /// 整えた材質値から風による最大変位[m]を返す。
    inline float MaxVertexAnimationDisplacementMeters(const VertexAnimationParams& params)
    {
        return params.Mode == VertexAnimationMode::None
                   ? 0.0f
                   : params.Amplitude * VertexAnimationMaxWindStrength * (1.0f + params.BranchFactor);
    }

    /// ディゾルブの材質の GBuffer のプログラムの名前。
    inline constexpr const char* DissolveGBufferProgramName = "Dissolve";
    /// 縁の発光の上限[nits]。GLSL の DISSOLVE_EDGE_EMISSIVE_NITS_MAX（Common/Dissolve.glsl）と一致させる。
    inline constexpr float DissolveEdgeEmissiveNitsMax = 20000.0f;
    /// TAA が掛からないビューで縁に足すディザの幅（マスクの単位）。
    inline constexpr float DissolveNoTemporalAADitherWidth = 0.02f;
    /// 保護する骨の組のビットの語の数（骨の番号 0〜127。x = 0〜31、y = 32〜63、z = 64〜95、w = 96〜127）。
    inline constexpr uint32_t DissolveProtectBoneWordCount = 4u;

    struct DissolveMaterialData
    {
        float NoiseScale = 4.0f;                    ///< バインド姿勢の位置 1 m あたりのノイズの格子の数。範囲 (0, 1024]
        float EdgeWidth = 0.05f;                    ///< 縁の幅（マスクの単位）。範囲 [0, 1]
        float EdgeColor[3] = {1.0f, 0.45f, 0.12f};  ///< 縁の色（線形 RGB）。各成分 [0, 1]
        float EdgeEmissiveNits = 5000.0f;           ///< 縁の発光の輝度[nits]。範囲 [0, DissolveEdgeEmissiveNitsMax]
        float Direction[3] = {0.0f, 1.0f, 0.0f};    ///< 掃引の向き（バインド姿勢・局所の座標）。正規化して持つ。長さ 0 なら 0
        float DirectionBias = 0.0f;                 ///< 掃引の強さ（1 m あたりのマスクの増分）。範囲 [-64, 64]
        uint32_t ProtectBoneGroup[DissolveProtectBoneWordCount] = {0u, 0u, 0u, 0u}; ///< 最後まで残す骨のビットの組
    };

    /// 非有限値を既定値へ戻し、範囲と掃引の向きを整える。
    inline DissolveMaterialData SanitizeDissolveMaterialData(const DissolveMaterialData& in)
    {
        DissolveMaterialData result;
        if (std::isfinite(in.NoiseScale) && in.NoiseScale > 0.0f && in.NoiseScale <= 1024.0f)
        {
            result.NoiseScale = in.NoiseScale;
        }
        const auto clampOrDefault = [](float value, float maximum, float fallback)
        {
            return std::isfinite(value) ? std::fmax(0.0f, std::fmin(value, maximum)) : fallback;
        };
        result.EdgeWidth = clampOrDefault(in.EdgeWidth, 1.0f, result.EdgeWidth);
        for (uint32_t index = 0; index < 3u; ++index)
        {
            result.EdgeColor[index] = clampOrDefault(in.EdgeColor[index], 1.0f, result.EdgeColor[index]);
        }
        result.EdgeEmissiveNits = clampOrDefault(in.EdgeEmissiveNits, DissolveEdgeEmissiveNitsMax,
                                                result.EdgeEmissiveNits);
        if (std::isfinite(in.Direction[0]) && std::isfinite(in.Direction[1]) && std::isfinite(in.Direction[2]))
        {
            // 有限の大きな成分でも長さの計算があふれないよう倍精度で求める。
            const double x = static_cast<double>(in.Direction[0]);
            const double y = static_cast<double>(in.Direction[1]);
            const double z = static_cast<double>(in.Direction[2]);
            const double length = std::sqrt(x * x + y * y + z * z);
            for (uint32_t index = 0; index < 3u; ++index)
            {
                result.Direction[index] = length > 1.0e-6
                                              ? static_cast<float>(static_cast<double>(in.Direction[index]) / length)
                                              : 0.0f;
            }
        }
        if (std::isfinite(in.DirectionBias) && in.DirectionBias >= -64.0f && in.DirectionBias <= 64.0f)
        {
            result.DirectionBias = in.DirectionBias;
        }
        for (uint32_t index = 0; index < DissolveProtectBoneWordCount; ++index)
        {
            result.ProtectBoneGroup[index] = in.ProtectBoneGroup[index];
        }
        return result;
    }

    /**
     * @brief マテリアル作成情報
     */
    struct MaterialCreateData
    {
        TextureHandle AlbedoTexture;
        TextureHandle NormalTexture;
        TextureHandle MetallicTexture;
        TextureHandle RoughnessTexture;
        TextureHandle AOTexture;
        /// ORMを1枚に詰めたテクスチャ（R=AO・G=粗さ・B=メタリック）。有効なときは Metallic/Roughness/AO の
        /// 別々のテクスチャとスカラー値より優先する。
        TextureHandle ORMTexture;
        TextureHandle HeightTexture; ///< ディスプレイスメントマップ（POM用）
        /// sRGB の発光テクスチャ。発光 = テクスチャの rgb × EmissiveColor × EmissiveLuminanceNits。
        TextureHandle EmissiveTexture;

        /// NormalTexture が2チャンネル（BC5。RG に接空間法線の XY）のとき true。Z はシェーダーが XY から戻す。
        /// false なら従来どおり RGB に接空間法線を持つ。
        bool bNormalTwoChannel = false;
        /// 法線マップの XY に掛ける倍率（glTF の normalTexture.scale。既定 1）。
        float NormalScale = 1.0f;

        float HeightScale = 0.05f; ///< POMの高さスケール（0.0～0.1程度が自然）

        /// 金属度・粗さのスカラー値（0～1）。対応するテクスチャが無いときにこの値を使う。
        /// 負は未指定で、テクスチャが無ければ既定値（金属度0・粗さ0.5）になる。
        float Metallic = -1.0f;
        float Roughness = -1.0f;

        float EmissiveColor[3] = {0.0f, 0.0f, 0.0f};
        float EmissiveLuminanceNits = 0.0f; ///< 輝度(nits)。EmissiveColorはY=1 chromaticity。

        BlendMode Blend = BlendMode::Opaque;
        /// Masked の Test の閾値。RenderMaterialStore が有限の 0〜1 に正規化（非有限は 0.5）。
        float AlphaCutoff = 0.5f;
        /// Blend が Masked のときだけ効く切り抜き方式。
        AlphaClipMode AlphaClip = AlphaClipMode::Test;
        /// 半透明のとき、被覆率を Scene.Reactive へ積み TAA の残像を抑える。既定は書かない。
        /// 雨・粒子は TAA の後の段で合成するのが推奨で、これは TAA の前に描く半透明だけに使う。
        bool bWritesReactive = false;
        ShadingModel Shading = ShadingModel::DefaultLit;
        // 並びは ShadingParamP0・P1・Reserved・CoverageScale。負は未指定で、RenderMaterialStore のコピー時に正規化する。
        float ShadingParams[ShadingParamCount] = {-1.0f, -1.0f, -1.0f, -1.0f};
        bool bTwoSided = false;
        bool bCastShadows = true;
        /// 鏡面反射を持たない純ランバートの面にする（照明の尺度の検証用の灰色の板など）。直接光・環境光とも
        /// アルベド/π の拡散だけを数え、誘電体の F0（0.04）の鏡面と、その分の拡散の減りを掛けない。GBuffer の経路だけが読む
        bool bDiffuseOnly = false;
        /// 視界の確保でカメラと主人公の間に入ったときにディザで抜く遮蔽物（幹・低木・廃墟の欠片）。
        /// GBuffer の切り抜きの変種で描くため早期の深度試験を失う。印は薄い遮蔽物だけに付け、大きな遮蔽物へ広げない。
        /// 影の描画には効かない。
        bool bViewClearanceOccluder = false;

        Container::String Program; ///< GBuffer プログラムの名前。空は標準。
        Container::String DebugName;
        float BaseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f}; ///< リニア空間のベースカラーRGBA
        /// Shading が ShadingModel::Fur のときだけ効く。ほかでは店が既定値にして無効のままにする。
        FurMaterialData Fur;
        /// CPU で濡れやすさを引くための領域マップの写し。描画には使わず、無ければ領域 0 として扱う。
        Container::TSharedPtr<const FurRegionMap> FurRegionTexels;
        /// GBuffer・影の頂点シェーダーが風で揺らす。MegaGeometry は対象外。
        VertexAnimationParams VertexAnimation;
        /// Program が DissolveGBufferProgramName のときだけ効く。ほかでは店が既定値にする。
        /// 閾値はインスタンスの P0（無ければ材質の P0）を使う。
        DissolveMaterialData Dissolve;
        /// 店は読まない。GetData の値から作り直した CreateData でも店が採番し直す。
        uint64_t Revision = 0;
    };

    /**
     * @brief マテリアルリソースデータ（内部用）
     */
    struct MaterialResourceData
    {
        TextureHandle AlbedoTexture;
        TextureHandle NormalTexture;
        TextureHandle MetallicTexture;
        TextureHandle RoughnessTexture;
        TextureHandle AOTexture;
        TextureHandle ORMTexture; ///< ORMを1枚に詰めたテクスチャ（R=AO・G=粗さ・B=メタリック）。有効なら別々の枠より優先
        TextureHandle HeightTexture; ///< ディスプレイスメントマップ（POM用）
        /// sRGB の発光テクスチャ。発光 = テクスチャの rgb × EmissiveColor × EmissiveLuminanceNits。
        TextureHandle EmissiveTexture;

        bool bNormalTwoChannel = false; ///< NormalTexture が2チャンネル（BC5）。Zはシェーダーが戻す
        /// 法線マップの XY に掛ける倍率（glTF の normalTexture.scale。既定 1）。
        float NormalScale = 1.0f;

        float HeightScale = 0.05f; ///< POMの高さスケール

        float Metallic = -1.0f;  ///< 金属度のスカラー値。負は未指定（MaterialCreateData::Metallic）
        float Roughness = -1.0f; ///< 粗さのスカラー値。負は未指定（MaterialCreateData::Roughness）

        float EmissiveColor[3] = {0.0f, 0.0f, 0.0f};
        float EmissiveLuminanceNits = 0.0f; ///< 輝度(nits)。EmissiveColorはY=1 chromaticity。

        BlendMode Blend = BlendMode::Opaque;
        /// Masked の Test の閾値。RenderMaterialStore が有限の 0〜1 に正規化（非有限は 0.5）。
        float AlphaCutoff = 0.5f;
        /// Blend が Masked のときだけ効く切り抜き方式。
        AlphaClipMode AlphaClip = AlphaClipMode::Test;
        /// 半透明のとき、被覆率を Scene.Reactive へ積み TAA の残像を抑える。既定は書かない。
        /// 雨・粒子は TAA の後の段で合成するのが推奨で、これは TAA の前に描く半透明だけに使う。
        bool bWritesReactive = false;
        ShadingModel Shading = ShadingModel::DefaultLit;
        // 並びは ShadingParamP0・P1・Reserved・CoverageScale。負は未指定で、RenderMaterialStore のコピー時に正規化する。
        float ShadingParams[ShadingParamCount] = {-1.0f, -1.0f, -1.0f, -1.0f};
        bool bTwoSided = false;
        bool bCastShadows = true;
        bool bDiffuseOnly = false; ///< 鏡面の無い純ランバート（MaterialCreateData::bDiffuseOnly）
        /// 視界の確保でカメラと主人公の間に入ったときにディザで抜く遮蔽物（幹・低木・廃墟の欠片）。
        /// GBuffer の切り抜きの変種で描くため早期の深度試験を失う。印は薄い遮蔽物だけに付け、大きな遮蔽物へ広げない。
        /// 影の描画には効かない。
        bool bViewClearanceOccluder = false;

        uint32_t RefCount = 0;
        GBufferProgramId ProgramId = kStandardGBufferProgramId; ///< Program から事前に計算した ID。
        Container::String Program; ///< GBuffer プログラムの名前。空は標準。
        Container::String DebugName;
        float BaseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f}; ///< リニア空間のベースカラーRGBA
        /// Shading が ShadingModel::Fur のときだけ効く。ほかでは店が既定値にして無効のままにする。
        FurMaterialData Fur;
        /// CPU で濡れやすさを引くための領域マップの写し。描画には使わず、無ければ領域 0 として扱う。
        Container::TSharedPtr<const FurRegionMap> FurRegionTexels;
        /// GBuffer・影の頂点シェーダーが風で揺らす。MegaGeometry は対象外。
        VertexAnimationParams VertexAnimation;
        /// Program が DissolveGBufferProgramName のときだけ効く。ほかでは店が既定値にする。
        /// 閾値はインスタンスの P0（無ければ材質の P0）を使う。
        DissolveMaterialData Dissolve;
        /// 店が採番する版。Create で 1、Update の成功ごとに 1 進み、写した側が古さを見分ける。
        uint64_t Revision = 0;
    };

    /// ディゾルブのプログラムを使う材質かを返す。
    inline bool IsDissolveMaterial(const MaterialResourceData* material)
    {
        static const GBufferProgramId DissolveProgramId = MakeGBufferProgramId(DissolveGBufferProgramName);
        return material != nullptr && material->ProgramId == DissolveProgramId;
    }

    /// インスタンス、材質、0 の順で閾値を選び、0〜1 に収める。NaN は未指定として扱う。
    inline float ResolveDissolveThreshold(float instanceP0, const MaterialResourceData* material)
    {
        const float materialP0 = material != nullptr ? material->ShadingParams[ShadingParamP0] : -1.0f;
        const float value = ResolveShadingParam(instanceP0, materialP0, ShadingParamP0);
        return std::fmax(0.0f, std::fmin(value, 1.0f));
    }

    /// 有効な風の頂点アニメを持つ材質かを返す。
    inline bool MaterialHasVertexAnimation(const MaterialResourceData* material)
    {
        return material != nullptr && material->VertexAnimation.Mode != VertexAnimationMode::None;
    }

    /**
     * @brief レイ命中時に使う材質値のフレームスナップショット
     *
     * 色値はシーンリニアのまま保持し、FramePacketが所有する。
     */
    struct RayTracingHitMaterialSnapshot
    {
        float BaseColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        float EmissiveColor[3] = {0.0f, 0.0f, 0.0f};
        float EmissiveLuminanceNits = 0.0f;

        /**
         * @brief GBufferと同じ規則のinstance色（custom dataの非0成分、既定1）
         *
         * ラスタのアルベドはinstance色×アルベドtextureで、材質のBaseColorは使わない。
         * パストレーサーは同じ規則で表面色を作る。
         */
        float ObjectColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};

        /** @brief パストレーサーが解決する材質texture。無効なら白・平坦法線・黒・中間灰を使う。 */
        TextureHandle AlbedoTexture;
        TextureHandle NormalTexture;
        TextureHandle MetallicTexture;
        TextureHandle RoughnessTexture;
        /** @brief ORMを1枚に詰めたtexture。有効ならMetallic/Roughnessの別々の枠より優先する。 */
        TextureHandle ORMTexture;
        /** @brief NormalTextureが2チャンネル（BC5）で、Zを戻す必要がある。 */
        bool bNormalTwoChannel = false;

        /** @brief 光線でアルベドの被覆率を閾値と比較するための材質値。 */
        bool bAlphaMasked = false;
        float AlphaCutoff = 0.5f;
        float AlphaCoverageMultiplier = 1.0f;

        /**
         * @brief パストレーサーだけが読む、平均の色の面に加える線形色と粗さ。
         *
         * AverageSurfaceRoughness が 0 以上なら、アルベドの最も粗いミップ × ObjectColor
         * + AverageSurfaceOffset を面の色とし、金属度を 0 にする。負なら通常の材質を使う。
         */
        float AverageSurfaceOffset[3] = {0.0f, 0.0f, 0.0f};
        float AverageSurfaceRoughness = -1.0f;
    };

    inline RayTracingHitMaterialSnapshot MakeRayTracingHitMaterialSnapshot(
        const MaterialResourceData* materialData)
    {
        RayTracingHitMaterialSnapshot snapshot;
        if (materialData == nullptr)
        {
            return snapshot;
        }

        for (std::uint32_t index = 0; index < 4u; ++index)
        {
            snapshot.BaseColor[index] = materialData->BaseColor[index];
        }
        for (std::uint32_t index = 0; index < 3u; ++index)
        {
            snapshot.EmissiveColor[index] = materialData->EmissiveColor[index];
        }
        snapshot.EmissiveLuminanceNits = materialData->EmissiveLuminanceNits;
        snapshot.AlbedoTexture = materialData->AlbedoTexture;
        snapshot.NormalTexture = materialData->NormalTexture;
        snapshot.MetallicTexture = materialData->MetallicTexture;
        snapshot.RoughnessTexture = materialData->RoughnessTexture;
        snapshot.ORMTexture = materialData->ORMTexture;
        snapshot.bNormalTwoChannel = materialData->bNormalTwoChannel;
        if (materialData->Blend == BlendMode::Masked)
        {
            snapshot.bAlphaMasked = true;
            snapshot.AlphaCutoff = materialData->AlphaCutoff;
            const float coverage = materialData->ShadingParams[ShadingParamCoverageScale];
            snapshot.AlphaCoverageMultiplier = coverage >= 0.0f ? coverage : 1.0f;
        }
        return snapshot;
    }

    // ========================================
    // マテリアル定義
    // ========================================

    /**
     * @brief マテリアル作成情報
     *
     * MaterialResources経由でマテリアルを作成するための情報。
     */
    struct MaterialCreateInfo
    {
        // シェーダー
        ShaderHandle VertexShader;
        ShaderHandle PixelShader;

        // マテリアル設定
        BlendMode Blend = BlendMode::Opaque;
        ShadingModel Shading = ShadingModel::DefaultLit;

        // テクスチャ
        Container::VariableArray<TextureSlot> TextureSlots;

        // パラメータ
        Container::VariableArray<MaterialParameter> Parameters;

        // レンダリング設定
        bool bTwoSided = false;      // 両面描画
        bool bCastShadows = true;    // 影を落とす
        bool bReceiveShadows = true; // 影を受ける
        bool bWireframe = false;     // ワイヤーフレーム表示
        float AlphaCutoff = 0.5f;    // アルファカットオフ（Masked用）

        // デバッグ
        Container::String DebugName;
    };

    /**
     * @brief マテリアルGPUデータ（内部用）
     *
     * Renderingシステムが管理する内部構造体。
     */
    struct MaterialGPUData
    {
        PipelineHandle Pipeline;

        ShaderHandle VertexShader;
        ShaderHandle PixelShader;

        BlendMode Blend = BlendMode::Opaque;
        ShadingModel Shading = ShadingModel::DefaultLit;

        Container::VariableArray<TextureSlot> TextureSlots;
        Container::VariableArray<MaterialParameter> Parameters;

        bool bTwoSided = false;
        bool bCastShadows = true;
        bool bReceiveShadows = true;
        float AlphaCutoff = 0.5f;

        uint32_t RefCount = 0;
        Container::String DebugName;
    };

    /**
     * @brief マテリアル記述子（Game側向け）
     *
     * Game側がマテリアルの情報を参照するための読み取り専用構造体。
     */
    struct MaterialDescriptor
    {
        MaterialHandle Handle;

        BlendMode Blend = BlendMode::Opaque;
        ShadingModel Shading = ShadingModel::DefaultLit;

        uint32_t TextureSlotCount = 0;
        uint32_t ParameterCount = 0;

        bool bTwoSided = false;
        bool bCastShadows = true;
        bool bReceiveShadows = true;

        Container::String Name;

        bool IsValid() const { return Handle.IsValid(); }
    };

    // ========================================
    // マテリアルインスタンス
    // ========================================

    /**
     * @brief マテリアルインスタンスパラメータオーバーライド
     *
     * ベースマテリアルのパラメータを個別にオーバーライドするための構造体
     */
    struct MaterialInstanceOverride
    {
        MaterialHandle BaseMaterial;

        // オーバーライドするテクスチャ
        Container::VariableArray<TextureSlot> TextureOverrides;

        // オーバーライドするパラメータ
        Container::VariableArray<MaterialParameter> ParameterOverrides;

        /**
         * @brief テクスチャをオーバーライド
         */
        void SetTexture(const Container::String &slotName, TextureHandle texture)
        {
            for (auto &slot : TextureOverrides)
            {
                if (slot.Name == slotName)
                {
                    slot.Texture = texture;
                    return;
                }
            }
            TextureSlot newSlot;
            newSlot.Name = slotName;
            newSlot.Texture = texture;
            TextureOverrides.push_back(newSlot);
        }

        /**
         * @brief Floatパラメータをオーバーライド
         */
        void SetFloat(const Container::String &name, float value)
        {
            for (auto &param : ParameterOverrides)
            {
                if (param.Name == name)
                {
                    param.Value = MaterialParameterValue::CreateFloat(value);
                    return;
                }
            }
            ParameterOverrides.push_back(MaterialParameter(name, MaterialParameterValue::CreateFloat(value)));
        }

        /**
         * @brief Float4パラメータ（色など）をオーバーライド
         */
        void SetColor(const Container::String &name, float r, float g, float b, float a = 1.0f)
        {
            for (auto &param : ParameterOverrides)
            {
                if (param.Name == name)
                {
                    param.Value = MaterialParameterValue::CreateFloat4(r, g, b, a);
                    return;
                }
            }
            ParameterOverrides.push_back(MaterialParameter(name, MaterialParameterValue::CreateFloat4(r, g, b, a)));
        }
    };

} // namespace NorvesLib::Core::Rendering

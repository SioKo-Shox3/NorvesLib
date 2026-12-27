#pragma once

// 主カメラの視錐台でスキンの描画を省く純関数。
// 保守的な判定で、面をまたぐものと境界の無いものは残す。
// 画面と影の誤差から LOD を選び、部位の描画範囲を組み立てる。

#include "Asset/SkinnedMeshLodTables.h"
#include "Container/Span.h"
#include "Math/GeometryTypes.h"
#include "Math/MatrixUtils.h"

namespace NorvesLib::Core::Rendering
{
    struct CameraViewConstants;
    struct DrawCommand;
    struct SkinnedPartDraw;

    struct SkinnedViewFrustum
    {
        Math::ClipSpaceFrustumPlanes Planes;
        bool bValid = false;
    };

    // CameraViewConstants::BuildForDevice(...).ViewProjectionMatrix を渡す。
    SkinnedViewFrustum MakeSkinnedViewFrustum(const Math::Matrix4x4& viewProjection);

    bool ComputeSkinnedWorldBounds(const Math::AABB& localBounds, const Math::Matrix4x4& worldMatrix,
        Math::AABB& outWorldBounds);

    // 部位の境界の数が表と一致し、指定の箱が有限で Min <= Max ならその箱を選ぶ。
    // 部位の箱を選べないときは bHasWholeBounds が真なら描画全体の箱を選び、どちらも無ければ false。
    bool SelectSkinnedPartLocalBounds(Container::Span<const Math::AABB> partBounds, size_t tablePartCount, size_t partIndex,
        const Math::AABB& wholeBounds, bool bHasWholeBounds, Math::AABB& outLocalBounds);

    // 部位または描画全体のローカル境界を WorldMatrix で世界空間に変換する。求められなければ false。
    bool ComputeSkinnedPartWorldBounds(const DrawCommand& command, size_t tablePartCount, size_t partIndex,
        Math::AABB& outWorldBounds);

    // 表の全部位に描く=1、対象サブメッシュで mayContain が false の部位だけ省く=0 を書く。
    // 世界の境界を求められない部位は描く。
    template <typename MayContain>
    void BuildSkinnedPartVisibility(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex, const DrawCommand& command,
        MayContain&& mayContain, Container::VariableArray<uint8_t>& outVisible)
    {
        const size_t partCount = tables.Parts.size();
        outVisible.assign(partCount, 1);
        for (size_t partIndex = 0; partIndex < partCount; ++partIndex)
        {
            if (tables.Parts[partIndex].SubMeshIndex != subMeshIndex)
            {
                continue;
            }

            Math::AABB worldBounds;
            if (ComputeSkinnedPartWorldBounds(command, partCount, partIndex, worldBounds) && !mayContain(worldBounds))
            {
                outVisible[partIndex] = 0;
            }
        }
    }

    bool IsSkinnedBoundsInView(const Math::AABB& localBounds, const Math::Matrix4x4& worldMatrix,
        const SkinnedViewFrustum& frustum);

    /** @brief 描画全体の境界に試験の頂点変位を含めるかを返す。部位の表が無い描画は従来どおり変位を含めない。 */
    bool ShouldExpandSkinnedDrawForVertexAnimationTest(const DrawCommand& command, bool bVertexAnimationTestDisplacement);

    /**
     * @param bVertexAnimationTestDisplacement 真のとき、部位の表を持つ変位対象の描画は試験の頂点変位を境界に含める。
     */
    bool IsSkinnedDrawInView(const DrawCommand& command, const SkinnedViewFrustum& frustum,
        bool bVertexAnimationTestDisplacement = false);

    // 描画の定数。既定値は仮の値。
    struct SkinnedLodSettings
    {
        float ScreenErrorThresholdPixels = 1.0f;
        float RefineFactor = 1.0f;
        float CoarsenFactor = 0.8f;
        float ShadowErrorPerTexel = 1.0f;
    };

    inline constexpr SkinnedLodSettings DefaultSkinnedLodSettings{};

    struct SkinnedLodView
    {
        Math::Vector3 CameraPosition;
        float VerticalFieldOfViewRadians = 0.0f;
        float ViewportHeightPixels = 0.0f;
        bool bValid = false;
    };

    SkinnedLodView MakeSkinnedLodView(const CameraViewConstants& camera, uint32_t viewportHeightPixels);

    float ComputeSkinnedMaxWorldScale(const Math::Matrix4x4& world);

    // ワールド空間の点と箱の最短距離（m）。箱の内側では 0。
    float ComputeSkinnedBoundsDistance(const Math::AABB& worldBounds, const Math::Vector3& point);

    // オブジェクト空間の誤差を、ワールド空間の距離（m）から画面誤差（px）に換算する。
    float ComputeSkinnedScreenErrorPixels(float errorObjectUnits, float maxWorldScale, float distance,
        const SkinnedLodView& view);

    uint32_t UpdateSkinnedGBufferLod(uint32_t currentLod, Container::Span<const Skeletal::SkinLodV1> lods,
        float maxWorldScale, float distance, const SkinnedLodView& view,
        const SkinnedLodSettings& settings = DefaultSkinnedLodSettings);

    // 球が写る 90° キューブ面の軸方向の距離の下限から、1 テクセルの幅（m）を見積もる。
    // 距離や解像度から正の有限値を求められないときは 0。
    float ComputeSkinnedCubeFaceTexelMeters(const Math::Vector3& boundsCenter, float boundsRadius,
        const Math::Vector3& lightPosition, uint32_t faceResolution);

    uint32_t SelectSkinnedShadowLod(uint32_t gbufferLod, Container::Span<const Skeletal::SkinLodV1> lods,
        float maxWorldScale, float texelWorldMeters, const SkinnedLodSettings& settings = DefaultSkinnedLodSettings);

    uint32_t ApplySkinnedLodLimits(uint32_t lod, uint32_t lodCount, uint32_t minLod, int32_t forcedLod);

    struct SkinnedPartDrawOptions
    {
        Container::Span<const uint8_t> PartVisible; // 表の部位順の描く=1、省く=0。空なら全部位を描く。
        bool bFrontToBack = false; // 主カメラに近い部位から並べる。
    };

    // 表の部位順に描画範囲を組み立てる。可視の列で 0 が指定された部位を省く。
    void BuildSkinnedPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> partLods, Container::VariableArray<SkinnedPartDraw>& outPartDraws,
        Container::Span<const uint8_t> partVisible = {});

    // 表の部位順の LOD、可視、境界までの距離から、見える部位を距離順に並べる。同距離は部位番号順。
    // 並べた後で隣り合い、索引が連続し、LOD が同じ範囲を結合する。距離が未指定または NaN の部位は無限遠とみなす。
    void BuildSkinnedPartDrawsFrontToBack(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> partLods, Container::Span<const uint8_t> partVisible,
        Container::Span<const float> partDistances, Container::VariableArray<uint32_t>& scratchOrder,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws);

    // gbufferPartLods は表の部位順で、主カメラの LOD に制限と固定指定を適用済みの値。
    // ストアを書き換えない純関数。呼び出しごとに入力と別の作業領域と出力を渡せば、並列の記録から呼べる。
    void BuildSkinnedShadowPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> gbufferPartLods, float maxWorldScale, float shadowTexelWorldMeters,
        uint32_t minLod, int32_t forcedLod, Container::VariableArray<uint8_t>& scratchPartLods,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws,
        const SkinnedLodSettings& settings = DefaultSkinnedLodSettings,
        Container::Span<const uint8_t> partVisible = {});
} // namespace NorvesLib::Core::Rendering

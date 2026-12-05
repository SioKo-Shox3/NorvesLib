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

    bool IsSkinnedBoundsInView(const Math::AABB& localBounds, const Math::Matrix4x4& worldMatrix,
        const SkinnedViewFrustum& frustum);

    bool IsSkinnedDrawInView(const DrawCommand& command, const SkinnedViewFrustum& frustum);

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

    void BuildSkinnedPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> partLods, Container::VariableArray<SkinnedPartDraw>& outPartDraws);

    // gbufferPartLods は表の部位順で、主カメラの LOD に制限と固定指定を適用済みの値。
    // ストアを書き換えない純関数。呼び出しごとに入力と別の作業領域と出力を渡せば、並列の記録から呼べる。
    void BuildSkinnedShadowPartDraws(const Skeletal::SkinLodTablesV1& tables, uint32_t subMeshIndex,
        Container::Span<const uint8_t> gbufferPartLods, float maxWorldScale, float shadowTexelWorldMeters,
        uint32_t minLod, int32_t forcedLod, Container::VariableArray<uint8_t>& scratchPartLods,
        Container::VariableArray<SkinnedPartDraw>& outPartDraws,
        const SkinnedLodSettings& settings = DefaultSkinnedLodSettings);
} // namespace NorvesLib::Core::Rendering

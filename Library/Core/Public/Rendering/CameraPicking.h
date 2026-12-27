#pragma once

#include "Rendering/SceneProxy.h"
#include "Math/GeometryTypes.h"

namespace NorvesLib::Core::Rendering
{

    /**
     * @brief 内部解像度の画素座標からピッキングレイを構築します。
     *
     * screenX/screenY は camera.Viewport と同じ内部解像度の画素座標です。
     * 窓の座標は呼び出し側で換算してください。関数内で camera.Viewport.X/Y を原点とする
     * 座標に変換します。Viewport 外または無効な Viewport では false を返します。
     * Perspective/Orthographic の両方に対応し、RHI や Scene には依存しません。
     */
    bool BuildPickingRay(const CameraProxy& camera, float screenX, float screenY, Math::Ray& outRay);

    /**
     * @brief 画面矩形が囲むワールド空間の視錐台を構築します。
     *
     * 矩形の両端 (x0, y0) と (x1, y1) は camera.Viewport と同じ内部解像度の画素座標です。
     * Perspective 限定で、Orthographic では false を返します。Viewport 外の矩形は内側へクランプします。
     * 縮退した矩形、near <= 0、far <= near、法線縮退では false を返します。
     * 入力座標は反転していても正規化して扱います。
     */
    bool BuildScreenRectFrustum(
        const CameraProxy& camera,
        float x0,
        float y0,
        float x1,
        float y1,
        Math::Frustum& outFrustum);

    /**
     * @brief 中心点と外周点からワールド空間の選択球を構築します。
     *
     * 中心点と外周点は camera.Viewport と同じ内部解像度の画素座標で指定します。
     * centerX/centerY のピッキングレイ上で centerAlongRayDistance にある点を球中心とし、
     * edgeX/edgeY のピッキングレイとカメラ forward に垂直な中心平面との交点までを半径にします。
     * 入力が非有限、Viewport 外、距離が正でない、平面交差不能、半径縮退の場合は false を返します。
     * false を返す場合 outSphere は変更しません。
     */
    bool BuildSelectionSphere(
        const CameraProxy& camera,
        float centerX,
        float centerY,
        float edgeX,
        float edgeY,
        float centerAlongRayDistance,
        Math::Sphere& outSphere);

} // namespace NorvesLib::Core::Rendering

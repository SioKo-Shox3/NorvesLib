#pragma once

#include "GeometryTypes.h"

namespace NorvesLib::Math
{

/**
 * @brief 頂点と各面の平面で表す凸包。既定では無効で、作成や変換に失敗しても出力は変わらない。
 *
 * 世界座標の原点から遠くても形の精度を保つため、頂点と平面は Center からの相対座標で持つ。
 * Normal は外向きの単位法線で、Distance は支持値 max(Normal・頂点) を切り上げた値。
 * 視錐台の Plane とは向きが逆で、Normal・p <= Distance が内側になる。
 */
class ConvexHull
{
public:
    static constexpr uint32_t MaxVertexCount = 64;
    static constexpr uint32_t MaxPlaneCount = 2 * MaxVertexCount - 4;

    /// Center を原点として作る。凸包の面はすべて渡すこと。
    /// 面の不足は検出しない。面が欠けるとレイが開いた側を素通りし、頂点を使う判定と食い違う。
    static bool Create(const Vector3* vertices, uint32_t vertexCount,
                       const Plane* planes, uint32_t planeCount, ConvexHull& out);

    /// axes[i] は各単位軸の変換先。拡大縮小、鏡映、せん断を含められる。source と out は同じでもよい。
    static bool Transform(const ConvexHull& source, const Vector3& translation,
                          const Vector3 (&axes)[3], ConvexHull& out);

    bool IsValid() const
    {
        return m_VertexCount != 0;
    }

    const Vector3& GetCenter() const
    {
        return m_Center;
    }

    uint32_t GetVertexCount() const
    {
        return m_VertexCount;
    }

    const Vector3& GetVertex(uint32_t index) const
    {
        return m_Vertices[index];
    }

    uint32_t GetPlaneCount() const
    {
        return m_PlaneCount;
    }

    const Plane& GetPlane(uint32_t index) const
    {
        return m_Planes[index];
    }

    /// 世界座標で全頂点を囲む境界を返す。
    AABB GetBounds() const;

    /// 全頂点の相対座標について、各成分の絶対値の最大値を返す。
    float GetMaxExtent() const;

private:
    void AddVertex(const Vector3& vertex);

    Vector3 m_Center;
    AABB m_LocalBounds;
    uint32_t m_VertexCount = 0;
    uint32_t m_PlaneCount = 0;
    Vector3 m_Vertices[MaxVertexCount];
    Plane m_Planes[MaxPlaneCount];
};

/// 距離は Direction の長さを単位とし、法線は入った面の外向き。始点が内側か表面なら距離 0・零法線。
/// 当たらなければ出力を変えない。
bool RayIntersectsConvexHull(const Ray& ray, const ConvexHull& hull, double& outDistance, Vector3& outNormal);

} // namespace NorvesLib::Math

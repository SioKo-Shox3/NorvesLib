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
    /// 変換後の頂点に面の法線方向の厚さが残らないと失敗するが、軸を 0 につぶす変換では
    /// 単精度の丸めで厚さが残ることがあるため、呼び出し側で除くこと。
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

/// 接触または侵入なら真。Normal は A から B への単位法線で、A はその逆向きに Depth だけ押し出す。
/// 接触だけなら深さは 0。Point は両方の表面の証人点の中点。離れていれば出力を変えない。
bool ComputeContact(const Sphere& a, const ConvexHull& b, GeometryContact& outContact);
bool ComputeContact(const OBB& a, const ConvexHull& b, GeometryContact& outContact);
bool ComputeContact(const Capsule& a, const ConvexHull& b, GeometryContact& outContact);
bool ComputeContact(const ConvexHull& a, const ConvexHull& b, GeometryContact& outContact);

/// 半径を含む距離は離れていれば正、接触で 0、侵入で負。bPenetrating は接触も含む。
/// NormalAToB は A から B への単位法線、PointA と PointB はそれぞれの表面の証人点。
/// 計算は倍精度で行い、返す距離と座標は単精度に丸める。
GeometrySeparation ComputeSeparation(const Sphere& a, const ConvexHull& b);
GeometrySeparation ComputeSeparation(const OBB& a, const ConvexHull& b);
GeometrySeparation ComputeSeparation(const Capsule& a, const ConvexHull& b);
GeometrySeparation ComputeSeparation(const ConvexHull& a, const ConvexHull& b);

/// direction の向きに最大 maxDistance まで並進する。Point は凸包上の点、Normal は押し出す向き。
/// 始点での接触も初期重なりに含む。IterationLimit は接触を確定できた位置まで進めなかったことを示す。
/// 計算と許容幅の判定は倍精度で行う。返す Distance は float に切り捨て、Point などは単精度に丸める。
/// 凸包を囲む箱の中で max(|x|, |y|, |z|) が取る最小値を求める。
/// 許容幅はこの最小値に RelativeTolerance を掛けた値と DistanceTolerance の大きい方で、掃引の間は変わらない。
/// 触れずに通り過ぎる場合に Hit を返すのは、返す位置の隙間が許容幅以内のときだけ。
/// 許容幅が計算誤差より小さいと、ほぼ触れている位置で接触か分離かを確定できず、離れていても IterationLimit を返すことがある。
GeometrySweepHit SweepSphere(const Sphere& a, const ConvexHull& b, const Vector3& direction,
                            float maxDistance, const GeometrySweepSettings& settings = {});
GeometrySweepHit SweepCapsule(const Capsule& a, const ConvexHull& b, const Vector3& direction,
                             float maxDistance, const GeometrySweepSettings& settings = {});

} // namespace NorvesLib::Math

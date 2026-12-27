// filepath: c:\Users\<user>\Documents\NorvesLib\Library\Math\Public\Transform.h
#pragma once

#include "MathForward.h"
#include "MathTypes.h"
#include "Vector3.h"
#include "Quaternion.h"
#include "Matrix4x4.h"
#include "MatrixUtils.h"

namespace NorvesLib::Math 
{

/**
 * @brief トランスフォームクラス（位置、回転、拡縮）
 */
struct NORVES_ALIGN(16) Transform
{
public:
    Vector3 position;      // 位置
    Quaternion rotation;   // 回転
    Vector3 scale;         // 拡縮

    // コンストラクタ
    Transform() 
        : position(Vector3::Zero)
        , rotation(Quaternion::Identity)
        , scale(Vector3::One) 
    {}

    Transform(const Vector3& inPosition, const Quaternion& inRotation, const Vector3& inScale)
        : position(inPosition)
        , rotation(inRotation)
        , scale(inScale)
    {}

    // 位置のみ指定するコンストラクタ
    explicit Transform(const Vector3& inPosition)
        : position(inPosition)
        , rotation(Quaternion::Identity)
        , scale(Vector3::One)
    {}

    // 位置と回転を指定するコンストラクタ
    Transform(const Vector3& inPosition, const Quaternion& inRotation)
        : position(inPosition)
        , rotation(inRotation)
        , scale(Vector3::One)
    {}

private:
    static Vector3 ComponentMultiply(const Vector3& lhs, const Vector3& rhs)
    {
        return Vector3(lhs.x * rhs.x, lhs.y * rhs.y, lhs.z * rhs.z);
    }

public:

    // 演算子オーバーロード
    bool operator==(const Transform& other) const 
    {
        return (position == other.position) && 
               (rotation == other.rotation) && 
               (scale == other.scale);
    }

    bool operator!=(const Transform& other) const 
    {
        return !(*this == other);
    }

    // トランスフォームの合成 (親 * 子)
    Transform operator*(const Transform& other) const 
    {
        Transform result;
        
        // スケールされた子の位置を親の空間に回転させ、親の位置に加算
        result.position = position + rotation * ComponentMultiply(scale, other.position);
        
        // 回転の合成
        result.rotation = rotation * other.rotation;
        
        // スケールの合成
        result.scale = ComponentMultiply(scale, other.scale);
        
        return result;
    }

    // 局所軸での拡縮、回転、並進の順に点を変換する行ベクトル用の行列を返す。並進は行 3 に置く。
    Matrix4x4 ToMatrix() const
    {
        return MatrixUtils::CreateWorldRowVector(position, rotation, scale);
    }

    // ローカル空間のベクトルをワールド空間に変換
    Vector3 TransformPoint(const Vector3& point) const 
    {
        return position + rotation * ComponentMultiply(scale, point);
    }

    // ローカル空間の方向ベクトルをワールド空間に変換（位置の影響を受けない）
    Vector3 TransformDirection(const Vector3& direction) const 
    {
        return rotation * direction;
    }

    // ローカル空間のベクトルをワールド空間に変換（スケールの影響を受けるが、位置の影響を受けない）
    Vector3 TransformVector(const Vector3& vector) const 
    {
        return rotation * ComponentMultiply(scale, vector);
    }

    // 逆トランスフォームの取得
    Transform Inverse() const 
    {
        // 逆回転
        Quaternion invRotation = Quaternion(-rotation.x, -rotation.y, -rotation.z, rotation.w);
        
        // 逆スケール
        Vector3 invScale(
            scale.x != 0.0f ? 1.0f / scale.x : 0.0f,
            scale.y != 0.0f ? 1.0f / scale.y : 0.0f,
            scale.z != 0.0f ? 1.0f / scale.z : 0.0f
        );
        
        // 逆位置：-(R^-1 * P)
        Vector3 invPosition = invRotation * (position * -1.0f);
        
        return Transform(invPosition, invRotation, invScale);
    }

    // 静的定数
    static const Transform Identity;
};

// 静的メンバの初期化
inline const Transform Transform::Identity(
    Vector3::Zero,
    Quaternion::Identity,
    Vector3::One
);

} // namespace NorvesLib::Math

#pragma once

#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Math/GeometryTypes.h"
#include "Math/Transform.h"
#include "Scene/SceneQuery.h"

#include <cstdint>

namespace NorvesLib::Math
{
    class ConvexHull;
}

namespace NorvesLib::Modules::Physics
{
    enum class EPhysicsResult : uint8_t
    {
        Success,
        InvalidArgument,
        WrongThread,
        NotRegistered,
        Duplicate,
        InvalidState,
    };

    struct PhysicsCallbackHandle
    {
        static constexpr uint32_t InvalidIndex = UINT32_MAX;

        uint32_t Index = InvalidIndex;
        uint32_t Generation = 0;

        constexpr bool IsValid() const
        {
            return Index != InvalidIndex && Generation != 0;
        }

        constexpr bool operator==(const PhysicsCallbackHandle& other) const
        {
            return Index == other.Index && Generation == other.Generation;
        }
    };

    enum class EPhysicsBodyType : uint8_t
    {
        Static,
        Dynamic,
        Kinematic,
    };

    /// Entity を持たない静的コライダー（detached）の形状。イベントの通知先は持たない。
    enum class EStaticColliderShape : uint8_t
    {
        /// 球。
        Sphere,
        /// 箱。
        Box,
        /// カプセル。
        Capsule,
        /// 凸包。
        Convex,
    };

    /// チャンクに登録する detached コライダーの記述。常に静的で、イベントの通知先を持たない。
    struct StaticColliderDesc
    {
        /// コライダーの形状。
        EStaticColliderShape Shape = EStaticColliderShape::Sphere;
        /// 球・カプセルの半径。
        float Radius = 0.5f;
        /// カプセルの線分の長さの半分。ColliderComponent の m_CapsuleHalfHeight と同じ意味。
        float CapsuleHalfHeight = 0.5f;
        /// 箱の半分の大きさ。
        Math::Vector3 HalfExtents = Math::Vector3(0.5f, 0.5f, 0.5f);
        /// ワールドの変換（位置・回転・拡大）。
        Math::Transform WorldTransform;
        /// コライダーが属する衝突レイヤーの集合。
        Core::Scene::PhysicsCollisionMask Layer = Core::Scene::DefaultPhysicsLayer;
        /// 衝突の対象にするレイヤーの集合。
        Core::Scene::PhysicsCollisionMask Mask = Core::Scene::AllPhysicsLayers;
        /// 結果の従来の SurfaceId に写す地形の層番号（G5-GR38）。登録簿の Surface には入れない。
        uint8_t SurfaceId = Core::Scene::kInvalidPhysicsSurfaceId;
        /// 登録簿の表面の添字。地形の層の番号は入れない。bHasSurface が false なら使わない。
        Core::Scene::SurfaceId Surface{};
        /// Surface を明示したか。
        bool bHasSurface = false;
        /// 登録簿の表面の名前。空でなければ Surface・bHasSurface より優先する。
        /// 登録時と登録簿の改訂時に同じ ColliderHandle のまま解決する。未知の名前は Default となり、登録簿が一度警告する。
        Core::Container::String SurfaceName;
        /// 呼び手が設定する任意のデータ。
        uint64_t UserData = 0;
        /// detached はトリガーを持てないため、true は登録時に拒否する。
        bool bTrigger = false;
        /// 局所座標の凸包。形状が Convex のときだけ使う。
        Core::Container::TSharedPtr<const Math::ConvexHull> Convex;
    };

    /// 常に静的でイベントの通知先を持たない detached コライダー群のチャンクを識別する鍵。
    struct StaticColliderChunkKey
    {
        /// 呼び手が決める 64 ビットの鍵。
        uint64_t Value = 0;

        /// 鍵の値が等しいかを返す。
        constexpr bool operator==(const StaticColliderChunkKey& other) const
        {
            return Value == other.Value;
        }
    };

    /// 剛体の接触を解くための設定。各項目の初期値は仮の値。
    struct PhysicsContactSolverSettings
    {
        /// 速度と位置をそれぞれ繰り返し解く回数（1～64 回）。
        uint32_t IterationCount = 8;
        /// 法線方向に近づく速さがこの値（m/s）未満なら反発させない。
        float RestitutionMinimumSpeed = 0.5f;
        /// 押し戻さずに残すめり込みの深さ（m）。
        float AllowedPenetration = 0.001f;
    };

    struct PhysicsContactEvent
    {
        Core::Scene::ColliderHandle Self;
        Core::Scene::ColliderHandle Other;
        Math::GeometryContact Contact;
        /// この接触で 1 歩の間に積算した法線方向の力積（N·s）。重なりの通知では 0。
        float NormalImpulse = 0.0f;
        /// 受け手側のコライダーの表面。明示が無ければ Default。
        Core::Scene::SurfaceId SelfSurface{};
        /// 相手側のコライダーの表面。明示が無ければ Default。
        Core::Scene::SurfaceId OtherSurface{};
    };
} // namespace NorvesLib::Modules::Physics

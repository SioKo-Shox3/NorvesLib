#pragma once

#include "Component/Component.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Delegate/Delegate.h"
#include "Math/Transform.h"
#include "Object/EntityHandle.h"
#include "Physics/PhysicsTypes.h"
#include "Scene/SurfaceTypes.h"

namespace NorvesLib::Core::Rendering::Terrain
{
    class TerrainHeightField;
}

namespace NorvesLib::Modules::Physics
{
    class PhysicsModule;

    class ColliderComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(ColliderComponent, Core::Component::Component)

    public:
        /// 表面の名前を設定し、すぐ登録簿で解決する。空で明示を外す。
        /// 名前の形式が不正なら InvalidArgument を返して旧値を保つ。結果には次の公開で反映する。
        EPhysicsResult SetSurface(Core::Container::StringView name);
        /// 解決済みの表面。明示なし・未知の名前は Default。
        Core::Scene::SurfaceId GetSurface() const { return m_Surface; }

        EPhysicsResult SetSphere(float radius);
        EPhysicsResult SetBox(const Math::Vector3& halfExtents);
        EPhysicsResult SetCapsule(float radius, float halfHeight);
        /// 高さ場は静的なコライダーとして働く。所有者の変換は平行移動だけで、回転・拡大は拒否してログに出す。
        /// 表面の番号は高さ場では使わず、当たりの点の層の番号を返す。
        EPhysicsResult SetHeightField(Core::Container::TSharedPtr<const Core::Rendering::Terrain::TerrainHeightField> heightField);
        /// 局所座標の凸包を設定する。複数のコライダーで共有できる。渡した後は中身を変更しないこと。
        /// 所有者の拡大率は頂点に軸ごとに掛かる。どれかの軸が 0 なら衝突判定の対象から外れる。
        /// 表面の番号は球・箱・カプセルと同じ扱い。
        EPhysicsResult SetConvex(Core::Container::TSharedPtr<const Math::ConvexHull> hull);
        /// 球・箱・カプセル・凸包の表面の番号を設定する。高さ場では当たりの点の層の番号を返す。
        EPhysicsResult SetSurfaceId(uint8_t surfaceId);
        uint8_t GetSurfaceId() const { return m_SurfaceId; }
        // 局所scaleは1。回転なしは既存形状の平行移動、回転ありは非一様scaleを保守的に包む。
        // 値の変更は次のpublish/明示refreshで反映し、Entityやbody速度は変更しない。
        EPhysicsResult SetLocalPose(const Math::Transform& localPose);
        const Math::Transform& GetLocalPose() const
        {
            return m_LocalPose;
        }
        EPhysicsResult SetTrigger(bool bTrigger);
        // GameThread専用。bit名/割当はゲーム所有。0と複数bitも有効、公開snapshot反映は次のpublish。
        EPhysicsResult SetCollisionLayer(Core::Scene::PhysicsCollisionMask layer);
        EPhysicsResult SetCollisionMask(Core::Scene::PhysicsCollisionMask mask);
        EPhysicsResult SetUserData(uint64_t userData);
        Core::Scene::PhysicsCollisionMask GetCollisionLayer() const { return m_CollisionLayer; }
        Core::Scene::PhysicsCollisionMask GetCollisionMask() const { return m_CollisionMask; }
        uint64_t GetUserData() const { return m_UserData; }
        Core::Scene::ColliderHandle GetColliderHandle() const;
        /// GameThread 専用。直前の固定ステップで、どちらかがトリガーの組として重なった相手のうち、
        /// 今も登録されていて有効な EntityHandle を持つ相手を返す。通知の配送中はそのステップの組を参照する。
        /// outEntities は呼び出しの最初に空にし、失敗した場合は空のまま返す。
        EPhysicsResult GetOverlappingEntities(Core::Container::VariableArray<Core::EntityHandle>& outEntities) const;
        EPhysicsResult AddOnOverlapBegin(Core::Delegate<void, const PhysicsContactEvent&> callback, PhysicsCallbackHandle& outHandle);
        EPhysicsResult RemoveOnOverlapBegin(PhysicsCallbackHandle handle);
        EPhysicsResult AddOnOverlapEnd(Core::Delegate<void, const PhysicsContactEvent&> callback, PhysicsCallbackHandle& outHandle);
        EPhysicsResult RemoveOnOverlapEnd(PhysicsCallbackHandle handle);
        EPhysicsResult AddOnHit(Core::Delegate<void, const PhysicsContactEvent&> callback, PhysicsCallbackHandle& outHandle);
        EPhysicsResult RemoveOnHit(PhysicsCallbackHandle handle);

        void Initialize() override;
        void Finalize() override;
        void OnPropertyApplied(const Core::ClassProperty& property) override;

        /// 登録簿の表面の名前。空なら表面を明示しない。保存・読み込みの対象。
        PROPERTY(Core::Container::String, SurfaceName)

    private:
        enum class EColliderShape : uint8_t
        {
            None,
            Sphere,
            Box,
            Capsule,
            HeightField,
            Convex,
        };

        struct ConvexData
        {
            Core::Container::TSharedPtr<const Math::ConvexHull> Local;
            Core::Container::TSharedPtr<const Math::ConvexHull> World;
            Math::Transform OwnerTransform;
            Math::Transform LocalPose;
        };

        struct CallbackSlot
        {
            Core::Delegate<void, const PhysicsContactEvent&> Callback;
            uint32_t Generation = 1;
            bool bOccupied = false;
            bool bRetired = false;
        };

        friend class PhysicsModule;

        Core::Scene::ColliderHandle m_ColliderHandle;
        Math::Transform m_LocalPose;
        float m_Radius = 0.0f;
        Math::Vector3 m_HalfExtents;
        float m_CapsuleHalfHeight = 0.0f;
        Core::Container::TSharedPtr<const Core::Rendering::Terrain::TerrainHeightField> m_HeightField;
        ConvexData m_Convex;
        EColliderShape m_Shape = EColliderShape::None;
        Core::Scene::SurfaceId m_Surface{};
        uint8_t m_SurfaceId = Core::Scene::kInvalidPhysicsSurfaceId;
        bool m_bHasShape = false;
        bool m_bTrigger = false;
        bool m_bHeightFieldTransformWarning = false;
        Core::Scene::PhysicsCollisionMask m_CollisionLayer = Core::Scene::DefaultPhysicsLayer;
        Core::Scene::PhysicsCollisionMask m_CollisionMask = Core::Scene::AllPhysicsLayers;
        uint64_t m_UserData = 0;
        EPhysicsResult m_LastRegistrationResult = EPhysicsResult::NotRegistered;
        Core::Container::VariableArray<CallbackSlot> m_OverlapBeginCallbacks;
        Core::Container::VariableArray<CallbackSlot> m_OverlapEndCallbacks;
        Core::Container::VariableArray<CallbackSlot> m_HitCallbacks;
        Core::Container::VariableArray<uint32_t> m_FreeOverlapBeginCallbackIndices;
        Core::Container::VariableArray<uint32_t> m_FreeOverlapEndCallbackIndices;
        Core::Container::VariableArray<uint32_t> m_FreeHitCallbackIndices;
    };
} // namespace NorvesLib::Modules::Physics

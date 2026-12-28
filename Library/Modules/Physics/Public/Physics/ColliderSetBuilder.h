#pragma once

#include "Physics/PhysicsTypes.h"

namespace NorvesLib::Core
{
    class Entity;

    namespace Asset
    {
        class CollisionAssetResource;
    } // namespace Asset
} // namespace NorvesLib::Core

namespace NorvesLib::Modules::Physics
{
    struct ColliderSetOptions
    {
        Core::Scene::PhysicsCollisionMask Layer = Core::Scene::DefaultPhysicsLayer;
        Core::Scene::PhysicsCollisionMask Mask = Core::Scene::AllPhysicsLayers;
        uint64_t UserData = 0;
    };

    enum class EColliderSetStatus : uint8_t
    {
        Success,
        AssetNotLoaded,
        NoShapes,
        NotInWorld,
        DynamicCompound,
        InvalidShape,
        PhysicsRejected,
        SpawnFailed,
    };

    struct ColliderSetResult
    {
        EColliderSetStatus Status = EColliderSetStatus::AssetNotLoaded;
        EPhysicsResult PhysicsResult = EPhysicsResult::Success; // PhysicsRejected のときだけ有効。
        uint32_t ChildCount = 0;
        uint32_t ConvexFallbackCount = 0;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == EColliderSetStatus::Success;
        }
    };

    /// 衝突形状の資産を Entity に載せる。GameThread 専用。
    class ColliderSetBuilder final
    {
    public:
        ColliderSetBuilder() = delete;

        /// 骨に属さない形を載せ替える。失敗した場合は元の当たりを保つ。
        [[nodiscard]] static ColliderSetResult Apply(Core::Entity& root, const Core::Asset::CollisionAssetResource& asset,
                                                     const ColliderSetOptions& options = {});

        /// 生成した子を削除し、手動で付けたものも含めて root のコライダーを無効にする。
        static bool Remove(Core::Entity& root);
    };
} // namespace NorvesLib::Modules::Physics

#pragma once

#include "Container/VariableArray.h"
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
    /// 骨に属さない形（GetShapes()）をすべて資産内の順に out の末尾へ追加する。骨ごとの形は使わない。
    /// 正の等方拡大だけを受け付ける。軸ごとに倍率が違うと、傾いた形を位置・回転・拡大の組で表せない。
    /// 3 軸の倍率の最大差が X 軸の倍率の 1e-4 倍以内なら等方とみなす。
    /// 資産が読み込まれていない場合、対象の形がない場合、変換や形が不正な場合は、
    /// out を変更せずに false を返す。形の一部だけを追加することはない。
    [[nodiscard]] bool BuildStaticColliderDescs(const Core::Asset::CollisionAssetResource& asset,
                                                const Math::Transform& instanceWorld,
                                                Core::Scene::PhysicsCollisionMask layer,
                                                Core::Scene::PhysicsCollisionMask mask,
                                                uint64_t userData,
                                                Core::Container::VariableArray<StaticColliderDesc>& out);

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

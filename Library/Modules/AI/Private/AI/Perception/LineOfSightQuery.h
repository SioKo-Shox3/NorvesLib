// 知覚の視線をまとめて固体の遮蔽を調べるための型と窓口。
#pragma once

#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include "Scene/PhysicsQueryTypes.h"
#include <cstdint>

namespace NorvesLib::Core::Scene
{
    class SceneQuery;
}

namespace NorvesLib::Modules::AI::Perception
{
    inline constexpr uint32_t kLineOfSightMaxIgnoredColliders = 4;

    struct LineOfSightRequest
    {
        Math::Vector3 From; ///< 目の位置（m）。
        Math::Vector3 To;   ///< 対象の可視点（m）。
        /// 自分と対象のコライダー。未使用の枠は無効なハンドルのままにする。
        Core::Scene::ColliderHandle IgnoreColliders[kLineOfSightMaxIgnoredColliders]{};
    };

    enum class ELineOfSightResult : uint8_t
    {
        Clear,        ///< 固体に遮られていない。
        Blocked,      ///< 固体に遮られた。
        AssumedVisible ///< 物理が判定できないため、見える扱いにする。
    };

    struct LineOfSightSettings
    {
        float ClearanceMeters = 0.02f; ///< レイを可視点の手前で止める余裕（m）。
        Core::Scene::PhysicsCollisionMask LayerMask = Core::Scene::AllPhysicsLayers;
    };

    /// 固体の透過率。遮られたときだけ 0、ほかは 1。
    constexpr float GetSolidTransmittance(ELineOfSightResult result)
    {
        return result == ELineOfSightResult::Blocked ? 0.0f : 1.0f;
    }

    /// ゲームスレッド専用。前の物理ステップの公開スナップショットを読み、作業配列を使い回す。
    class LineOfSightQuery
    {
    public:
        /// 要求ごとの結果を、要求と同じ順序で outResults に書く。
        void ExecuteBatch(const Core::Scene::SceneQuery& query, Core::Container::Span<const LineOfSightRequest> requests,
                          const LineOfSightSettings& settings, Core::Container::VariableArray<ELineOfSightResult>& outResults);

        /// 直近の呼び出しで、判定できず見える扱いにした件数。
        uint32_t GetLastAssumedVisibleCount() const { return m_LastAssumedVisibleCount; }

        /// 直近の呼び出しで物理へ渡したレイの本数。
        uint32_t GetLastRayCount() const { return static_cast<uint32_t>(m_Rays.size()); }

    private:
        Core::Container::VariableArray<Core::Scene::PhysicsQueryDesc> m_Rays;
        Core::Container::VariableArray<Core::Scene::PhysicsQueryHit> m_Hits;
        Core::Container::VariableArray<Core::Scene::PhysicsQueryBatchResult> m_BatchResults;
        Core::Container::VariableArray<size_t> m_RequestIndices;
        uint32_t m_LastAssumedVisibleCount = 0;
        Core::Scene::EPhysicsSceneQueryResult m_LastFailure = Core::Scene::EPhysicsSceneQueryResult::Success;
    };
}

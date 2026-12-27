// 飛行の障害物を物理シーンに照会し、進路を塞ぐ当たりと照会の失敗を区別する。
#pragma once

#include "AI/Flight/FlightController.h"
#include "Container/VariableArray.h"
#include "Scene/PhysicsQueryTypes.h"

namespace NorvesLib::Core::Scene
{
    class SceneQuery;
}

namespace NorvesLib::Modules::AI::Flight
{
    class SceneQueryFlightProbe final : public IFlightObstacleProbe
    {
    public:
        void Bind(const Core::Scene::SceneQuery* sceneQuery) { m_SceneQuery = sceneQuery; }
        void SetIgnoreEntity(Core::EntityHandle entity) { m_IgnoreEntity = entity; }

        EFlightProbeResult SweepSphere(const Math::Vector3& origin, float radius, const Math::Vector3& direction,
                                       float maxDistance, FlightProbeHit& outHit) const override;

    private:
        const Core::Scene::SceneQuery* m_SceneQuery = nullptr;
        Core::EntityHandle m_IgnoreEntity{};
        mutable Core::Container::VariableArray<Core::Scene::PhysicsQueryHit> m_Hits;
    };
}

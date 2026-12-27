// ファストトラベルの禁止理由を返し、プレイヤーの有無と交戦状態を調べる。
#include "FastTravelConditions.h"

#include "FastTravelPlayer.h"
#include "Gameplay/World/EncounterService.h"
#include "Gameplay/World/ZoneSensorComponent.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"

#include <utility>

namespace Game::FastTravel
{
    namespace
    {
        using NorvesLib::Core::Entity;
        using NorvesLib::Modules::Gameplay::World::EncounterService;
        using NorvesLib::Modules::Gameplay::World::ZoneSensorComponent;

        bool HasEngagedSensor(const Entity& entity, const EncounterService& encounters)
        {
            if (entity.IsPendingDestroy())
            {
                return false;
            }

            for (const auto* inner : entity.GetInners())
            {
                const auto* sensor = NorvesLib::Core::CastTo<ZoneSensorComponent>(inner);
                if (sensor && !sensor->IsPendingDestroy())
                {
                    // センサーの登録と同じく、持ち主の Entity 単位で問い合わせる。
                    if (encounters.IsSensorEngaged(entity.GetEntityHandle()))
                    {
                        return true;
                    }
                    break;
                }
            }
            for (const Entity* child : entity.GetChildEntities())
            {
                if (HasEngagedSensor(*child, encounters))
                {
                    return true;
                }
            }
            return false;
        }
    }

    FastTravelQueryCondition::FastTravelQueryCondition(const char* reasonKey)
        : m_ReasonKey(reasonKey)
    {
    }

    void FastTravelQueryCondition::SetQuery(NorvesLib::Core::Delegate<bool> query)
    {
        m_Query = std::move(query);
    }

    Container::String FastTravelQueryCondition::GetBlockReasonKey() const
    {
        return m_Query.InvokeIfBound() ? m_ReasonKey : Container::String{};
    }

    bool IsFastTravelPlayerMissing(NorvesLib::Core::World& world)
    {
        return !FindFastTravelPlayer(world).IsValid();
    }

    bool IsFastTravelPlayerEngaged(NorvesLib::Core::World& world, const EncounterService& encounters)
    {
        const auto player = FindFastTravelPlayer(world);
        return player.IsValid() && HasEngagedSensor(*player.Root, encounters);
    }
} // namespace Game::FastTravel

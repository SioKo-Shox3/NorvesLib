// マーカーの最初の Tick で痕跡を AI モジュールに登録する。
#include "Gameplay/Scent/ScentGameplay.h"

#include "AI/IAIModule.h"
#include "Ecs/EcsTypes.h"
#include "Engine/Engine.h"
#include "Gameplay/Level/ScentTrailComponent.h"
#include "Gameplay/Scent/ScentMarkerTrails.h"
#include "Gameplay/Scent/ScentSniffComponent.h"
#include "Gameplay/Scent/ScentWorldTerrainSource.h"
#include "Object/Entity.h"
#include "Object/World.h"

namespace Game::Gameplay::Scent
{
    namespace Core = NorvesLib::Core;
    namespace AI = NorvesLib::Modules::AI;
    using NorvesLib::Modules::Gameplay::Level::ScentTrailComponent;

    namespace
    {
        void TickMarker(Core::Component::Component& component, float)
        {
            auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry());
            const auto& marker = static_cast<const ScentTrailComponent&>(component);
            const auto* owner = marker.GetOwner();
            if (!ai || !owner)
            {
                return;
            }

            auto& trails = ai->GetScentTrails();
            if (trails.FindTrailBySource(owner->GetObjectId()) != AI::kInvalidScentTrailId)
            {
                return;
            }
            if (Core::Engine::GEngine)
            {
                ScentWorldTerrainSource terrain(Core::Engine::GEngine->GetTerrainSystem());
                RegisterScentTrailFromMarker(marker, trails, &terrain);
            }
            else
            {
                RegisterScentTrailFromMarker(marker, trails, nullptr);
            }
        }

        void RegisterMarkerTick(Core::World& world)
        {
            using namespace Core::Component;
            ComponentTickRegistration registration;
            registration.Name = "Scent.MarkerTrails";
            // シーン読み込み後、主群の最初の Tick で登録する。登録済みなら痕跡を 1 回検索して戻る。
            registration.bPrimaryGroupOnly = true;
            registration.Run = TickMarker;
            registration.Reads.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsWorldTransform>().Type);
            world.RegisterComponentTick(ScentTrailComponent::StaticClass(), registration);
        }
    }

    void RegisterScentTicks(Core::World& world)
    {
        RegisterMarkerTick(world);
        ScentSniffComponent::RegisterTick(world);
    }
}

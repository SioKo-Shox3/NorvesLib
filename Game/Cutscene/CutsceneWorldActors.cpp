// 配置キーに一致するアクターを数え、重複したキーを警告する。
#include "CutsceneWorldActors.h"

#include "Gameplay/Level/LevelMarkerComponent.h"
#include "Logging/LogMacros.h"
#include "Object/ObjectCast.h"

#include <cstring>

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using NorvesLib::Modules::Gameplay::Level::LevelMarkerComponent;

    Entity* FindPlacedActorByKey(World& world, Container::StringView key)
    {
        if (key.empty())
        {
            return nullptr;
        }

        Entity* match = nullptr;
        size_t count = 0;
        VisitWorldActors(world, [&](Entity& entity)
        {
            for (const auto* inner : entity.GetInners())
            {
                const auto* marker = CastTo<LevelMarkerComponent>(inner);
                if (!marker || marker->IsPendingDestroy())
                {
                    continue;
                }
                const auto& placedKey = *marker->getKey();
                if (placedKey.size() == key.size() && std::memcmp(placedKey.data(), key.data(), key.size()) == 0)
                {
                    match = &entity;
                    ++count;
                    break; // 同じ Entity に一致するマーカーが複数あっても一つと数える。
                }
            }
            return false;
        });

        if (count > 1)
        {
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_ACTORS stage=duplicate_key key=%s count=%zu 配置キーが重複しています。",
                               Container::String(key).c_str(), count);
            return nullptr;
        }
        return match;
    }
} // namespace Game::Cutscene

// 確認用の場面を完全一致で探し、一覧を列挙できるようにする。
#include "GameModes/CinematicShowcase/CinematicShowcaseScenes.h"

#include <cstring>

namespace Game::GameModes
{
    namespace
    {
#define CINEMATIC_SHOWCASE_ENTRY(name, cutscene, build, env) {name, cutscene, &build, env},
        constexpr CinematicShowcaseSceneEntry kScenes[] = {
            CINEMATIC_SHOWCASE_SCENES(CINEMATIC_SHOWCASE_ENTRY)
        };
#undef CINEMATIC_SHOWCASE_ENTRY
#undef CINEMATIC_SHOWCASE_SCENES
    } // namespace

    const CinematicShowcaseSceneEntry* FindCinematicShowcaseScene(const char* name)
    {
        if (name != nullptr)
        {
            for (const auto& scene : kScenes)
            {
                if (std::strcmp(scene.Name, name) == 0)
                {
                    return &scene;
                }
            }
        }
        return nullptr;
    }

    size_t GetCinematicShowcaseSceneCount()
    {
        return sizeof(kScenes) / sizeof(kScenes[0]);
    }

    const CinematicShowcaseSceneEntry* GetCinematicShowcaseScene(size_t index)
    {
        return index < GetCinematicShowcaseSceneCount() ? &kScenes[index] : nullptr;
    }
} // namespace Game::GameModes

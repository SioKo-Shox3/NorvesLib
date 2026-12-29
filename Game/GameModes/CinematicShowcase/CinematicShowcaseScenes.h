// 確認用の場面の一覧と、組み立てに渡す借用の文脈を宣言する。
#pragma once

#include "Core/Public/GameMode/GameModeContext.h"

#include <cstddef>

namespace Game::Cutscene
{
    class GameCutsceneBridge;
}

namespace Game::GameModes
{
    struct CinematicShowcaseData;

    struct CinematicShowcaseSceneContext
    {
        NorvesLib::Core::GameMode::GameModeContext& Mode;
        CinematicShowcaseData& Data;
        Cutscene::GameCutsceneBridge& Bridge;
    };

    struct CinematicShowcaseSceneEntry
    {
        const char* Name;
        const char* CutsceneName; // nullptr なら動画のモードを積む。
        bool (*Build)(CinematicShowcaseSceneContext&);
        void (*ApplyEnvironment)(CinematicShowcaseSceneContext&);
    };

    // 場面を追加する行から、組み立て関数の宣言と対応表を作る。
#define CINEMATIC_SHOWCASE_SCENES(X) \
    X("basic", "showcase_basic", BuildCinematicShowcaseBasicScene, ApplyCinematicShowcaseBasicEnvironment) \
    X("outdoor", "showcase_outdoor", BuildCinematicShowcaseOutdoorScene, ApplyCinematicShowcaseOutdoorEnvironment) \
    X("video", nullptr, BuildCinematicShowcaseBasicScene, ApplyCinematicShowcaseBasicEnvironment)

#define CINEMATIC_SHOWCASE_DECLARE(name, cutscene, build, env) bool build(CinematicShowcaseSceneContext&);
    CINEMATIC_SHOWCASE_SCENES(CINEMATIC_SHOWCASE_DECLARE)
#undef CINEMATIC_SHOWCASE_DECLARE

    void ApplyCinematicShowcaseBasicEnvironment(CinematicShowcaseSceneContext& ctx);
    void ApplyCinematicShowcaseOutdoorEnvironment(CinematicShowcaseSceneContext& ctx);

    /// 大文字小文字を区別して検索し、未知の名前と nullptr には nullptr を返す。
    const CinematicShowcaseSceneEntry* FindCinematicShowcaseScene(const char* name);
    size_t GetCinematicShowcaseSceneCount();
    /// 範囲外には nullptr を返す。
    const CinematicShowcaseSceneEntry* GetCinematicShowcaseScene(size_t index);
} // namespace Game::GameModes

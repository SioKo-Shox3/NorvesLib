// カットシーンの編集中にカメラ操作を受け付ける関数を定義する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorViewport.h"

namespace Game::Cutscene
{
    using NorvesLib::Core::GameMode::GameModeContext;

    void CutsceneEditorViewport::Enter(GameModeContext&, GameCutsceneBridge&)
    {
    }

    void CutsceneEditorViewport::Tick(GameModeContext&, CutsceneEditorState&, bool, float)
    {
    }

    void CutsceneEditorViewport::Leave(GameModeContext&)
    {
    }

    void CutsceneEditorViewport::DrawImGui(CutsceneEditorState&)
    {
    }
} // namespace Game::Cutscene

#endif

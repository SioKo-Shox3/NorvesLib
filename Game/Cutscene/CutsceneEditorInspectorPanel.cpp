// インスペクタと一覧の区画を描く。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorInspectorPanel.h"
#include "imgui.h"

namespace Game::Cutscene
{
    void CutsceneEditorInspectorPanel::Draw(CutsceneEditorState&)
    {
        ImGui::TextDisabled("インスペクタ(準備中)");
    }

    void CutsceneEditorInspectorPanel::DrawLists(CutsceneEditorState&)
    {
        ImGui::TextDisabled("イベントと診断の一覧(準備中)");
    }
} // namespace Game::Cutscene

#endif

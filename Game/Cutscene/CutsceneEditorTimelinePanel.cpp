// タイムラインの区画を描く。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorTimelinePanel.h"
#include "imgui.h"

namespace Game::Cutscene
{
    void CutsceneEditorTimelinePanel::Draw(CutsceneEditorState&)
    {
        ImGui::TextDisabled("タイムライン(準備中)");
    }
} // namespace Game::Cutscene

#endif

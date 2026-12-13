// カットシーンの編集画面で使う Ctrl キーの判定をまとめる。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "imgui.h"

namespace Game::Cutscene
{
    /// Ctrl が押されているかを返す。ImGui のモジュールは左右の Ctrl だけを送り、修飾キーの判定に使う ImGuiMod_Ctrl を送らないため、左右のキーも見る。
    inline bool IsCutsceneEditorCtrlDown()
    {
        return ImGui::GetIO().KeyCtrl || ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
    }
} // namespace Game::Cutscene

#endif

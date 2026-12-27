// カットシーンの編集画面と確認ダイアログを宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "Cutscene/CutsceneEditorInspectorPanel.h"
#include "Cutscene/CutsceneEditorTimelinePanel.h"
#include "ImGuiModule/IImGuiView.h"

namespace Game::Cutscene
{
    struct CutsceneEditorState;
    class CutsceneEditorViewport;

    class CutsceneEditorView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
        /// 状態とカメラの操作はサブルーチンから借りる。
        CutsceneEditorView(CutsceneEditorState& state, CutsceneEditorViewport& viewport);
        void OnImGui() override;
        const char* GetViewName() const override { return "CutsceneEditor"; }

    private:
        enum class Confirmation
        {
            None,
            Overwrite,
            Reload,
            Close,
            OverwriteAndClose
        };

        void DrawToolbar();
        void DrawReloadButton();
        void DrawConfirmation();
        void DrawPanels();

        CutsceneEditorState& m_State;
        CutsceneEditorViewport& m_Viewport;
        CutsceneEditorTimelinePanel m_Timeline;
        CutsceneEditorInspectorPanel m_Inspector;
        Confirmation m_Confirmation = Confirmation::None;
    };
} // namespace Game::Cutscene

#endif

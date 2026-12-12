// 選択内容の編集とイベントや診断の一覧を描く窓口を宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

namespace Game::Cutscene
{
    struct CutsceneEditorState;

    class CutsceneEditorInspectorPanel
    {
    public:
        /// 右に選んだキーと選んだトラックのクリップを描く。
        void Draw(CutsceneEditorState& state);
        /// 下にイベントと読み込み時や編集中の診断を一覧で描く。
        void DrawLists(CutsceneEditorState& state);
    };
} // namespace Game::Cutscene

#endif

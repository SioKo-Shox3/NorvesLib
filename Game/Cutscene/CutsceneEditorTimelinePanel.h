// タイムラインの描画と編集の窓口を宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

namespace Game::Cutscene
{
    struct CutsceneEditorState;

    class CutsceneEditorTimelinePanel
    {
    public:
        /// 左にトラックの木、中央にルーラーとレーンとキーを描く。編集は state.Model と再生ヘッドに反映する。
        void Draw(CutsceneEditorState& state);
    };
} // namespace Game::Cutscene

#endif

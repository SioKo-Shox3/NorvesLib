// 自由なカメラの操作とアクターの選択の窓口を宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

namespace NorvesLib::Core::GameMode
{
    struct GameModeContext;
}

namespace Game::Cutscene
{
    struct CutsceneEditorState;
    class GameCutsceneBridge;

    class CutsceneEditorViewport
    {
    public:
        /// 編集を始めるときにアクターの論理名を集め、自由なカメラの入力を登録する。
        void Enter(NorvesLib::Core::GameMode::GameModeContext& ctx, GameCutsceneBridge& bridge);
        /// プレイヤーの反映後に毎フレーム呼ぶ。Seek か差し替えをしたフレームでは bSeekedThisFrame が true になる。
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, CutsceneEditorState& state, bool bSeekedThisFrame, float deltaTime);
        /// 編集を終えるときに自由なカメラのショットと入力の登録を外す。2 回呼んでもよい。
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx);
        /// 右の区画の下に自由なカメラ、キーの取り込み、アクターの選択の操作を描く。
        void DrawImGui(CutsceneEditorState& state);
    };
} // namespace Game::Cutscene

#endif

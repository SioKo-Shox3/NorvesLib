// カットシーンのスクリプト登録と、モジュールが所有する呼び出し先を定義する。
#pragma once

#include "Container/VariableArray.h"
#include "GameMode/GameModeId.h"

namespace NorvesLib::Core
{
    class IScriptBindingRegistry;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Core::GameMode
{
    class GameModeRegistry;
} // namespace NorvesLib::Core::GameMode

namespace NorvesLib::Modules::Cinematic
{
    class CutscenePlaybackRegistry;

    struct CutsceneScriptBindingState
    {
        struct PushModeRegistration
        {
            Core::GameMode::GameModeRegistry* Registry = nullptr;
            Core::GameMode::GameModeId ModeId;
            Core::GameMode::GameModeId PushModeId;
        };

        CutscenePlaybackRegistry* Registry = nullptr;
        Core::Engine::Engine* Engine = nullptr;
        Core::Container::VariableArray<PushModeRegistration> PushModeRegistrations;
    };

    /// AngelScript に CutsceneHandle と PlayCutscene を登録する。
    /// 再生要求はモードの Enter で再生中になる。
    /// プレイヤーが再生を終えた時点で、モードの Pop を待たずに終了と答える。
    /// Enter に失敗したときや、モードの Leave 時と破棄時にも終了を記録する。
    /// 登録簿と元のモード ID の組ごとに、Cinematic が登録した転送用のモード ID を記録して Push に使う。
    /// 記録がないか転送用の登録が消えていたら、元のモード ID に .ScriptCutscenePush を付けて登録する。
    /// その名前が使われていれば、既存の登録を上書きせず、.1、.2 の順に番号を付けて最初に空いている名前を選ぶ。
    /// 転送用の生成関数は元のモード ID の生成関数を呼び、nullptr が返ったらその要求だけを Aborted で終える。
    /// Push が捨てられた場合は、Tick で遷移の待ち行列が空なら開始待ちの要求を Aborted で終える。
    /// 状態機械が GameModeStateMachine でない場合は、元のモード ID で Push する。
    void RegisterCutsceneScriptBindings(Core::IScriptBindingRegistry& registry, CutsceneScriptBindingState& state);
} // namespace NorvesLib::Modules::Cinematic

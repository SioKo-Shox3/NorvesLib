// カットシーンのスクリプト登録と、モジュールが所有する呼び出し先を定義する。
#pragma once

namespace NorvesLib::Core
{
    class IScriptBindingRegistry;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Modules::Cinematic
{
    class CutscenePlaybackRegistry;

    struct CutsceneScriptBindingState
    {
        CutscenePlaybackRegistry* Registry = nullptr;
        Core::Engine::Engine* Engine = nullptr;
    };

    /// AngelScript に CutsceneHandle と PlayCutscene を登録する。
    /// 再生要求はモードの Enter で再生中になる。
    /// プレイヤーが再生を終えた時点で、モードの Pop を待たずに終了と答える。
    /// Enter に失敗したときや、モードの Leave 時と破棄時にも終了を記録する。
    /// 再生要求は、元のモード ID ごとに 1 回だけ登録する転送用のモード ID で Push する。
    /// 転送用の生成関数は元のモード ID の生成関数を呼び、nullptr が返ったらその要求だけを Aborted で終える。
    /// Push が捨てられた場合は、Tick で遷移の待ち行列が空なら開始待ちの要求を Aborted で終える。
    /// 状態機械が GameModeStateMachine でない場合は、元のモード ID で Push する。
    void RegisterCutsceneScriptBindings(Core::IScriptBindingRegistry& registry, CutsceneScriptBindingState& state);
} // namespace NorvesLib::Modules::Cinematic

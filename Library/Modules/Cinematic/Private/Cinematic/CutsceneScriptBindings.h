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
    /// モードが作られず Enter に届かなかった要求は、遷移の待ち行列が空になった後の Tick で Aborted として終わる。
    void RegisterCutsceneScriptBindings(Core::IScriptBindingRegistry& registry, CutsceneScriptBindingState& state);
} // namespace NorvesLib::Modules::Cinematic

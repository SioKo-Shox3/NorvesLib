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
    /// 再生要求はモードの Enter で再生中になり、Leave または Enter の失敗で終了する。
    /// モード自体の生成に失敗すると Enter が呼ばれず、要求は開始待ちのまま残る。
    void RegisterCutsceneScriptBindings(Core::IScriptBindingRegistry& registry, CutsceneScriptBindingState& state);
} // namespace NorvesLib::Modules::Cinematic

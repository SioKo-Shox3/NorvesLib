// Audio のスクリプト登録と、モジュールが所有する呼び出し先を定義する。
#pragma once

namespace NorvesLib::Core
{
    class IScriptBindingRegistry;
} // namespace NorvesLib::Core

namespace NorvesLib::Modules::Audio
{
    class ISoundSystem;
} // namespace NorvesLib::Modules::Audio

namespace NorvesLib::Modules::Audio::Private
{
    struct AudioScriptBindingState
    {
        ISoundSystem* SoundSystem = nullptr;
    };

    void RegisterAudioScriptBindings(Core::IScriptBindingRegistry& registry, AudioScriptBindingState& state);
} // namespace NorvesLib::Modules::Audio::Private

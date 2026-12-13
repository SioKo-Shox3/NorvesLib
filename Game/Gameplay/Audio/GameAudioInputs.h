// 足音と環境音の入力を所有し、音声モジュールへの登録と解除を行う。
#pragma once

#include "QuadrupedFootstepComponent.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Modules::Audio
{
    class IAudioModule;
}

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;

    /// GameThread 専用。Engine が生きている間に登録し、破棄前に解除する。
    class GameAudioInputs final
    {
    public:
        GameAudioInputs();
        ~GameAudioInputs();
        GameAudioInputs(const GameAudioInputs&) = delete;
        GameAudioInputs& operator=(const GameAudioInputs&) = delete;

        /// 読み込みを試みた定義がすべて受理されれば true。失敗しても入力は登録する。
        bool Install(AudioModule::IAudioModule& audio, NorvesLib::Core::Engine::Engine& engine,
                     const NorvesLib::Core::Asset::AssetSystem& assets);
        void Uninstall();
        /// 最初のフレームから毎回、シミュレーション後に風の時刻を進める。
        void Tick();

        /// 四足を生成する側が登録後に呼ぶ。現在は呼び出すシーンがない。
        /// Animator と同じ Entity に足音を付け、最後に付けた Entity の足元で草の密度を調べる。
        QuadrupedFootstepComponent* AttachQuadruped(NorvesLib::Core::World& world, NorvesLib::Core::Entity& animatorEntity);

    private:
        struct Inputs;
        NorvesLib::Core::Container::TUniquePtr<Inputs> m_Inputs;
    };
} // namespace Game::Gameplay::Audio

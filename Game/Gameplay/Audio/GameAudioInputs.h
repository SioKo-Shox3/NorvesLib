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

    /// GameApplicationHandler が 1 つ持ち、起動時に音声モジュールへ登録し、Engine の破棄前に解除する。
    /// GameThread 専用。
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

        /// GameMode の生成関数で GameApplicationHandler::GetAudioInputs() の戻り値を受け取り、四足の生成後に呼ぶ。
        /// Install 前や Uninstall 後、指定した World が登録時と異なる場合は nullptr を返す。
        /// Entity が指定した World に属していない場合や Animator がない場合も nullptr を返す。
        /// Animator と同じ Entity に足音を付け、最後に付けた Entity の足元で草の密度を調べる。
        QuadrupedFootstepComponent* AttachQuadruped(NorvesLib::Core::World& world, NorvesLib::Core::Entity& animatorEntity);

    private:
        struct Inputs;
        NorvesLib::Core::Container::TUniquePtr<Inputs> m_Inputs;
    };
} // 名前空間 Game::Gameplay::Audio

// 起動時に音声定義を読み、四足への足音の取り付けから GameMode の後始末まで地表と環境の入力を管理する。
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

namespace NorvesLib::Core::GameMode
{
    class GameModeScope;
}

namespace NorvesLib::Modules::Audio
{
    class IAudioModule;
}

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;

    class AmbienceWindClock;

    /// GameThread 専用。起動時に定義を読み、四足に足音を取り付けるときに入力を作る。
    /// 入力を共有する最後の GameMode の後始末で、入力の登録を外して破棄する。
    class GameAudioInputs final
    {
    public:
        GameAudioInputs();
        ~GameAudioInputs();
        GameAudioInputs(const GameAudioInputs&) = delete;
        GameAudioInputs& operator=(const GameAudioInputs&) = delete;

        /// 音声定義を読み、風の時計を用意する。地表と環境の入力は作らない。
        /// 読み込みを試みた定義がすべて受理されれば true。
        bool Install(AudioModule::IAudioModule& audio, NorvesLib::Core::Engine::Engine& engine,
                     const NorvesLib::Core::Asset::AssetSystem& assets);

        /// アプリの終了時に OnPreShutdown から呼ぶ。
        /// 足音を取り付けた GameModeScope が残っていれば、入力と風の時計を残して戻る。
        /// 最後のスコープの BeforeEntities で登録を外し、入力、風の時計の順に破棄する。
        /// 該当するスコープがなければ、その場で片付ける。
        void Uninstall();

        /// 最初のフレームから毎回、シミュレーション後に風の時刻を進める。
        void Tick();

        /// GameMode の Enter などで ctx.WorldRef、ctx.ScopeRef、四足の Animator を持つ Entity を渡す。
        /// 初回に入力を作って登録し、各 scope の BeforeEntities でその scope を外す。最後の scope で登録を解除する。
        /// 草の密度は、残っている scope の中で最後に足音を取り付けた Entity の足元で調べる。
        /// Install 前や Uninstall 後は、入力の破棄を待っている間も含めて nullptr を返す。
        /// Engine または Entity の World が指定と異なる場合も nullptr を返す。
        /// Animator がない場合や足音のコンポーネントを作れない場合も nullptr を返す。
        QuadrupedFootstepComponent* AttachQuadruped(NorvesLib::Core::World& world,
                                                     NorvesLib::Core::GameMode::GameModeScope& scope,
                                                     NorvesLib::Core::Entity& animatorEntity);

    private:
        struct Inputs;
        void CreateInputs();
        void DetachScope(const NorvesLib::Core::GameMode::GameModeScope* scope);
        void ReleaseInputs();
        void Teardown();

        NorvesLib::Core::Engine::Engine* m_Engine = nullptr;
        NorvesLib::Core::Container::TUniquePtr<AmbienceWindClock> m_Clock;
        NorvesLib::Core::Container::TUniquePtr<Inputs> m_Inputs;
        bool m_bUninstallPending = false;
    };
} // 名前空間 Game::Gameplay::Audio

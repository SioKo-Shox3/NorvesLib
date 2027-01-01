// 音声定義の読み込み、AI への音の通知、足音と環境音の入力を管理する。
#pragma once

#include "ListenerOcclusionFilter.h"
#include "QuadrupedFootstepComponent.h"
#include "Container/PointerTypes.h"
#include "Rendering/SkyOcclusion.h"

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
    class NoiseSinkBridge;

    /// GameThread 専用。起動時に定義を読み、四足に足音を取り付けるときに入力を作る。
    /// 入力を共有する最後の GameMode の後始末で、入力の登録を外して破棄する。
    class GameAudioInputs final
    {
    public:
        GameAudioInputs();
        ~GameAudioInputs();
        GameAudioInputs(const GameAudioInputs&) = delete;
        GameAudioInputs& operator=(const GameAudioInputs&) = delete;

        /// 音声定義を読み、風の時計と AI への音の通知を用意し、遮蔽判定のフィルターを登録する。
        /// 地表と環境の入力は作らない。
        /// 読み込みを試みた定義がすべて受理されれば true。
        bool Install(AudioModule::IAudioModule& audio, NorvesLib::Core::Engine::Engine& engine,
                     const NorvesLib::Core::Asset::AssetSystem& assets);

        /// アプリの終了時に OnPreShutdown から呼ぶ。AI への音の通知と遮蔽判定のフィルターはその場で解除する。
        /// 足音を取り付けた GameModeScope が残っていれば、入力と風の時計を残して戻る。
        /// 最後のスコープの BeforeEntities で登録を外し、入力、風の時計の順に破棄する。
        /// 該当するスコープがなければ、その場で片付ける。
        void Uninstall();

        /// GameThread 専用。樹冠の割合を求める半径と標本の間隔を、現在と次回以降の入力に適用する。
        /// Uninstall 後も設定を保持する。
        void SetCanopyDensitySettings(const NorvesLib::Core::Rendering::CanopyDensitySettings& settings);

        /// 毎フレーム、シミュレーション後に風の時刻を進め、音の出来事を AI に渡す。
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
        void ReleaseAudioBindings();
        void Teardown();

        NorvesLib::Core::Engine::Engine* m_Engine = nullptr;
        NorvesLib::Core::Container::TUniquePtr<AmbienceWindClock> m_Clock;
        AudioModule::IAudioModule* m_Audio = nullptr;
        ListenerOcclusionFilter m_ListenerFilter;
        NorvesLib::Core::Container::TUniquePtr<NoiseSinkBridge> m_NoiseBridge;
        NorvesLib::Core::Rendering::CanopyDensitySettings m_CanopySettings{};
        NorvesLib::Core::Container::TUniquePtr<Inputs> m_Inputs;
        bool m_bUninstallPending = false;
    };
} // 名前空間 Game::Gameplay::Audio

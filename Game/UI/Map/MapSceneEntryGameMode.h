// GameMode の入場結果を MapRuntime に知らせるクラスと生成関数を宣言する。
#pragma once

#include "Container/PointerTypes.h"
#include "GameMode/GameModeRegistry.h"
#include "GameMode/IGameMode.h"

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;

    class MapRuntime;

    // 包んだ GameMode の Enter の結果を MapRuntime に知らせる。
    // Succeeded なら NotifySceneModeEntered、Failed なら NotifySceneModeEnterFailed を呼ぶ。
    // ほかの呼び出しは中のモードにそのまま渡す。
    class MapSceneEntryGameMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        MapSceneEntryGameMode(Container::TUniquePtr<IGameMode> mode, MapRuntime& runtime);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx,
                   NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        void Suspend(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Resume(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        const char* GetDebugName() const override;

    private:
        Container::TUniquePtr<IGameMode> m_Mode;
        MapRuntime& m_Runtime;
    };

    // creator が作るモードを MapSceneEntryGameMode で包む。モードを作れなかったときも入場の失敗として知らせる。
    [[nodiscard]] NorvesLib::Core::GameMode::GameModeRegistry::Creator WrapGameModeCreatorWithMapSceneEntry(
        MapRuntime& runtime, NorvesLib::Core::GameMode::GameModeRegistry::Creator creator);
}

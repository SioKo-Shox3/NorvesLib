// GameMode の入場成功と退場直前を知らせるクラスと生成関数を宣言する。
#pragma once

#include "Container/PointerTypes.h"
#include "Delegate/Delegate.h"
#include "GameMode/GameModeRegistry.h"
#include "GameMode/IGameMode.h"

namespace Game::FastTravel
{
    namespace Container = NorvesLib::Core::Container;

    // 通知はどちらも GameThread で行う。
    struct GameModeObserver
    {
        NorvesLib::Core::Delegate<void> OnEntered; // 中のモードの Enter が成功した直後に呼ぶ。
        NorvesLib::Core::Delegate<void> OnLeaving; // OnEntered を呼んだ場合だけ、Leave の直前に一度呼ぶ。
    };

    // 中のモードにすべての呼び出しを渡し、入場と退場を知らせる。GameThread 専用。
    class ObservedGameMode final : public NorvesLib::Core::GameMode::IGameMode
    {
    public:
        ObservedGameMode(Container::TUniquePtr<IGameMode> mode, GameModeObserver observer);

        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx,
                   NorvesLib::Core::GameMode::GameModeExitReason reason) override;
        void Suspend(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Resume(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        const char* GetDebugName() const override;

    private:
        Container::TUniquePtr<IGameMode> m_Mode;
        GameModeObserver m_Observer;
        bool m_bNotifiedEntered = false;
    };

    // creator が作るモードごとに通知先をコピーする。GameThread 専用。
    [[nodiscard]] NorvesLib::Core::GameMode::GameModeRegistry::Creator WrapGameModeCreatorWithObserver(
        GameModeObserver observer, NorvesLib::Core::GameMode::GameModeRegistry::Creator creator);
} // namespace Game::FastTravel

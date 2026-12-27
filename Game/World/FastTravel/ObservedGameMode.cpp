// GameMode の入場成功と退場直前を登録先に知らせる。
#include "World/FastTravel/ObservedGameMode.h"

#include <utility>

namespace Game::FastTravel
{
    using namespace NorvesLib::Core::GameMode;

    ObservedGameMode::ObservedGameMode(Container::TUniquePtr<IGameMode> mode, GameModeObserver observer)
        : m_Mode(std::move(mode)), m_Observer(std::move(observer))
    {
    }

    GameModeEnterResult ObservedGameMode::Enter(GameModeContext& ctx)
    {
        const auto result = m_Mode->Enter(ctx);
        if (result == GameModeEnterResult::Succeeded && m_Observer.OnEntered.IsBound())
        {
            m_bNotifiedEntered = true;
            m_Observer.OnEntered.InvokeIfBound();
        }
        return result;
    }

    void ObservedGameMode::Tick(GameModeContext& ctx, float deltaTime)
    {
        m_Mode->Tick(ctx, deltaTime);
    }

    void ObservedGameMode::Leave(GameModeContext& ctx, GameModeExitReason reason)
    {
        if (m_bNotifiedEntered)
        {
            m_bNotifiedEntered = false;
            m_Observer.OnLeaving.InvokeIfBound();
        }
        m_Mode->Leave(ctx, reason);
    }

    void ObservedGameMode::Suspend(GameModeContext& ctx)
    {
        m_Mode->Suspend(ctx);
    }

    void ObservedGameMode::Resume(GameModeContext& ctx)
    {
        m_Mode->Resume(ctx);
    }

    const char* ObservedGameMode::GetDebugName() const
    {
        return m_Mode->GetDebugName();
    }

    GameModeRegistry::Creator WrapGameModeCreatorWithObserver(GameModeObserver observer, GameModeRegistry::Creator creator)
    {
        if (!creator)
        {
            return {};
        }
        return [observer = std::move(observer), creator = std::move(creator)](
                   const GameModeParams& params) -> Container::TUniquePtr<IGameMode>
        {
            auto mode = creator(params);
            if (!mode)
            {
                return {};
            }
            return Container::MakeUnique<ObservedGameMode>(std::move(mode), observer);
        };
    }
} // namespace Game::FastTravel

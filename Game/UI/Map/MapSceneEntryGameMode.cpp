// 包んだ GameMode の入場結果と生成時の失敗を MapRuntime に知らせる。
#include "UI/Map/MapSceneEntryGameMode.h"

#include "UI/Map/MapRuntime.h"
#include <utility>

namespace Game::UI::Map
{
    using namespace NorvesLib::Core::GameMode;

    MapSceneEntryGameMode::MapSceneEntryGameMode(Container::TUniquePtr<IGameMode> mode, MapRuntime& runtime)
        : m_Mode(std::move(mode)), m_Runtime(runtime)
    {
    }

    GameModeEnterResult MapSceneEntryGameMode::Enter(GameModeContext& ctx)
    {
        const auto result = m_Mode->Enter(ctx);
        if (result == GameModeEnterResult::Succeeded)
        {
            m_Runtime.NotifySceneModeEntered();
        }
        else if (result == GameModeEnterResult::Failed)
        {
            m_Runtime.NotifySceneModeEnterFailed();
        }
        return result;
    }

    void MapSceneEntryGameMode::Tick(GameModeContext& ctx, float deltaTime)
    {
        m_Mode->Tick(ctx, deltaTime);
    }

    void MapSceneEntryGameMode::Leave(GameModeContext& ctx, GameModeExitReason reason)
    {
        m_Mode->Leave(ctx, reason);
    }

    void MapSceneEntryGameMode::Suspend(GameModeContext& ctx)
    {
        m_Mode->Suspend(ctx);
    }

    void MapSceneEntryGameMode::Resume(GameModeContext& ctx)
    {
        m_Mode->Resume(ctx);
    }

    const char* MapSceneEntryGameMode::GetDebugName() const
    {
        return m_Mode->GetDebugName();
    }

    GameModeRegistry::Creator WrapGameModeCreatorWithMapSceneEntry(MapRuntime& runtime, GameModeRegistry::Creator creator)
    {
        if (!creator)
        {
            return {};
        }
        return [&runtime, creator = std::move(creator)](const GameModeParams& params) -> Container::TUniquePtr<IGameMode>
        {
            auto mode = creator(params);
            if (!mode)
            {
                runtime.NotifySceneModeEnterFailed();
                return {};
            }
            return Container::MakeUnique<MapSceneEntryGameMode>(std::move(mode), runtime);
        };
    }
}

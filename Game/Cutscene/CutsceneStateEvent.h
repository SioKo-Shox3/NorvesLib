// タイムラインの state.set イベントをゲームの状態に反映する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"
#if NORVES_ENABLE_LOGGING
#include "Core/Public/Container/UnorderedSet.h"
#include "Core/Public/Text/IdentityPool.h"
#endif

namespace NorvesLib::Core::Save
{
    class GameStateStore;
}

namespace NorvesLib::Modules::Cinematic
{
    struct TimelineEvent;
}

namespace Game::Cutscene
{
    /// GameThread 専用。スキップ時もプレイヤーから受け取るたびに書き込む。
    class CutsceneStateEvent final
    {
    public:
        /// state.set なら書き込みの成否にかかわらず true を返し、ほかのイベントでは false を返す。
        bool TryApply(const NorvesLib::Modules::Cinematic::TimelineEvent& event,
                      NorvesLib::Core::Save::GameStateStore& store);

        /// キーごとの警告履歴を消す。
        void Reset();

#if NORVES_ENABLE_LOGGING
    private:
        NorvesLib::Core::Container::UnorderedSet<NorvesLib::Core::Identity,
                                                  NorvesLib::Core::Identity::Hasher> m_WarnedKeys;
#endif
    };
} // namespace Game::Cutscene

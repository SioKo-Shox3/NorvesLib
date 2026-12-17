// タイムラインの state.set イベントをゲームの状態に反映する。
#pragma once

#include "Cinematic/ICutsceneHost.h"
#include "Core/Public/Debug/DebugConfig.h"
#if NORVES_ENABLE_LOGGING
#include "Core/Public/Container/UnorderedSet.h"
#endif
#include "Core/Public/Container/String.h"
#include "Core/Public/Text/IdentityPool.h"

namespace NorvesLib::Core::Save
{
    class GameStateStore;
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

        /// 状態を変えず、警告も出さずに state.set のキーと書き込み後の値を分岐用の文字列で返す。
        /// 同じキーに仮の値があれば、その値を現在値として扱う。
        /// 登録済みの型に変換できない場合や、ほかのイベントでは false を返す。
        [[nodiscard]] bool TryPreview(const NorvesLib::Modules::Cinematic::TimelineEvent& event,
                                      const NorvesLib::Core::Save::GameStateStore& store,
                                      const NorvesLib::Modules::Cinematic::CutsceneStateLookup& readOverride,
                                      NorvesLib::Core::Container::String& outKey,
                                      NorvesLib::Core::Container::String& outValue) const;

        /// 登録済みの状態キーの値を分岐用の文字列で返す。
        [[nodiscard]] static bool TryReadFormatted(const NorvesLib::Core::Save::GameStateStore& store,
                                                  NorvesLib::Core::Identity key,
                                                  NorvesLib::Core::Container::String& outValue);

        /// キーごとの警告履歴を消す。
        void Reset();

#if NORVES_ENABLE_LOGGING
    private:
        NorvesLib::Core::Container::UnorderedSet<NorvesLib::Core::Identity,
                                                  NorvesLib::Core::Identity::Hasher> m_WarnedKeys;
#endif
    };
} // namespace Game::Cutscene

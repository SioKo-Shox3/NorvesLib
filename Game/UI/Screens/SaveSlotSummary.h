// 手動セーブの一覧に表示するスロットの状態と保存時の情報を定義する。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Save
{
    class GameStateStore;
} // namespace NorvesLib::Core::Save

namespace Game::UI
{
    enum class ESaveSlotState : uint8_t
    {
        Empty,
        Used,
        Unreadable,
        NewerVersion
    };

    struct SaveSlotSummary
    {
        uint32_t Slot = 0;
        ESaveSlotState State = ESaveSlotState::Empty;
        double PlaySeconds = 0.0;
        int64_t SavedAtUnix = 0;
    };

    /// firstSlot から番号順に count 件を読み、out を置き換える。個別の読み取り結果は State に入る。
    /// 主ファイルとバックアップからロードと同じ規則で候補を選ぶ。
    /// 選んだ進行データを読めないか、今のゲームに適用できない場合は Unreadable とする。
    /// 保存先が空か、末尾の番号が uint32_t の範囲を超える場合は out を空にして false を返す。
    bool ReadSaveSlotSummaries(const NorvesLib::Core::Container::String& directory, uint32_t firstSlot,
                               uint32_t count, const NorvesLib::Core::Save::GameStateStore& store,
                               NorvesLib::Core::Container::VariableArray<SaveSlotSummary>& out);
} // namespace Game::UI

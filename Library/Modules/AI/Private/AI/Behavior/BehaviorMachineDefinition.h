// 2 段の階層状態機械を構成する状態と遷移、JSON から定義を読む関数を宣言する。
#pragma once

#include "AI/Behavior/BehaviorPredicate.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Text/IdentityPool.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    inline constexpr size_t kMaxBehaviorStatesPerLevel = 16; ///< TStateMachine の StateCount と同じ上限。
    inline constexpr uint16_t kAnyBehaviorState = 0xFFFF; ///< どの状態からでも遷移できることを示す "*"。

    /// From と To は同じ段の状態の添字。From だけは kAnyBehaviorState も取る。
    struct BehaviorTransitionDef
    {
        uint16_t From = kAnyBehaviorState;
        uint16_t To = 0;
        BehaviorPredicate When;
    };

    struct BehaviorLeafDef
    {
        Core::Container::String Name;
        Core::Identity NameId;
        Core::Identity Behavior;
        Core::Identity TargetSlot; ///< 空なら先頭の対象を使う。
    };

    struct BehaviorParentDef
    {
        Core::Container::String Name;
        Core::Identity NameId;
        Core::Identity Behavior; ///< 子がないときに親自身が実行する行動。
        Core::Identity TargetSlot; ///< 親自身の行動が使うスロット。空なら先頭の対象を使う。
        Core::Container::VariableArray<BehaviorLeafDef> Children;
        uint16_t InitialChild = 0;
        Core::Container::VariableArray<BehaviorTransitionDef> Transitions; ///< 子どうしの遷移を記載順に保持する。
    };

    struct BehaviorMachineDefinition
    {
        Core::Container::VariableArray<BehaviorParentDef> States;
        uint16_t InitialState = 0;
        Core::Container::VariableArray<BehaviorTransitionDef> Transitions; ///< 親どうしの遷移を記載順に保持する。

        /// 親の添字を返す。見つからなければ -1 を返す。
        int32_t FindState(Core::Identity name) const;

        /// 指定した親の中で子の添字を返す。親または子がなければ -1 を返す。
        int32_t FindChild(uint16_t parent, Core::Identity name) const;
    };

    /// 読み込みに失敗したら out を変えず、項目のパスと理由を error に返す。
    bool ParseBehaviorMachineJson(Core::Container::Span<const uint8_t> json, BehaviorMachineDefinition& out,
                                  Core::Container::String& error);
} // namespace NorvesLib::Modules::AI

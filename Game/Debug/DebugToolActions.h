#pragma once

// ---------------------------------------------------------------------------
// デバッグの道具（シミュレーションのポーズ・1 歩・フリーカメラ）の入力アクションの参照 ID
//
// 文脈は Game::InputActions::DebugContext。型と既定のキーは Assets/Config/DefaultInputBindings.json の
// Debug の文脈に置く（キーは仮）。Debug の文脈が上にない場面（Gameplay など）では、同じ割り当てのキーを
// DebugToolInput が受け取る。
// ---------------------------------------------------------------------------

#include "Core/Public/Text/IdentityPool.h"

namespace Game::Debug::DebugToolActions
{
    using namespace NorvesLib::Core::literals;
    /// シミュレーションのポーズの切り替え
    inline constexpr auto DebugPause = "DebugPause"_id;
    /// ポーズ中に固定ステップを 1 つだけ進める
    inline constexpr auto DebugStep = "DebugStep"_id;
    /// デバッグのフリーカメラの切り替え
    inline constexpr auto DebugFreeCamera = "DebugFreeCamera"_id;
} // namespace Game::Debug::DebugToolActions

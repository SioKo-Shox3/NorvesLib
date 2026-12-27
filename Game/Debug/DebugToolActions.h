#pragma once

// ---------------------------------------------------------------------------
// デバッグの道具の入力アクションとフリーカメラ専用の入力文脈の参照 ID
//
// アクションの型と既定の割り当ては Assets/Config/DefaultInputBindings.json の Debug 文脈に置き、
// DebugToolInput が現在の文脈にかかわらず評価する。フリーカメラが有効な間は、アクションを持たない
// DebugCamera 文脈を積んでシーン側のアクションを止める。
// ---------------------------------------------------------------------------

#include "Core/Public/Text/IdentityPool.h"

namespace Game::Debug::DebugToolActions
{
    using namespace NorvesLib::Core::literals;
    /// フリーカメラがシーン側の入力アクションの評価を止めるために積む文脈
    inline constexpr auto DebugCameraContext = "DebugCamera"_id;

    /// シミュレーションのポーズの切り替え
    inline constexpr auto DebugPause = "DebugPause"_id;
    /// ポーズ中に固定ステップを 1 つだけ進める
    inline constexpr auto DebugStep = "DebugStep"_id;
    /// デバッグのフリーカメラの切り替え
    inline constexpr auto DebugFreeCamera = "DebugFreeCamera"_id;
    /// すべてのシェーダーを再読み込みする
    inline constexpr auto ReloadShaders = "ReloadShaders"_id;
} // namespace Game::Debug::DebugToolActions

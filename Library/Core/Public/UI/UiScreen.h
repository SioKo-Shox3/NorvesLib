// 画面の積みに載せる UI 画面と更新時の文脈を定義する。
#pragma once

#include "UI/UiWidgets.h"
#include "UI/UiInputTypes.h"

namespace NorvesLib::Core::UI
{
    class UiInteraction;

    struct UiScreenTickContext
    {
        const UiWidgetContext& Widgets;
        UiInteraction& Interaction;
        float RealDeltaSeconds = 0.0f;
        bool bIsTop = false; ///< 積みの一番上か。
    };

    /// GameThread 専用。所有者は Game・GameMode で、積みは借用する。破棄の前に積みから外す。
    /// 3 つの印は積んだ時点の値を積みが覚える（積んでいる間に替えても数え直さない）。
    class UiScreen
    {
    public:
        virtual ~UiScreen() = default;
        virtual void OnEnter() {}
        virtual void OnTick(const UiScreenTickContext& context) { (void)context; }
        virtual void OnLeave() {}
        /// フォーカスの部品が受けなかった決定・戻る・タブの切り替え。受けたら true。
        virtual bool OnAction(UiAction action) { (void)action; return false; }
        virtual const char* DebugName() const = 0;

        bool bPausesSimulation = false;
        bool bBlocksInput = false;
        /// ポインタで操作する画面はこの印を立てる。
        /// 方向キー・パッド・Tab で部品を操作する画面はモーダル（bBlocksInput）にする。
        /// カーソルを出さないモーダルの画面は、これらの入力で操作する。
        /// カーソルを出さない非モーダルの画面（HUD など）は表示だけに使う。
        /// キー・パッドのボタン・左スティックの操作や OS のカーソルの位置に応じて
        /// 部品を hover 状態にしたり、フォーカスを移したりしない。UI は入力を取り込まず、ゲームへ通す。
        /// ほかの画面がカーソルを出していても、この画面の部品はフォーカスの候補・当たり判定・ホイールの受け先に載らず、OnAction も呼ばれない。
        /// モーダル（bBlocksInput）中はこの印にかかわらず入力を取り込む。
        bool bShowsCursor = false;
    };
} // namespace NorvesLib::Core::UI

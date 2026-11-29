/// ファストトラベルの状態機械が GameThread から移動の可否を問い合わせるためのインターフェース。
/// カットシーン・遭遇・しがみつきなど、移動を禁止する条件を持つゲーム側のシステムが実装する。
#pragma once

#include "Core/Public/Container/String.h"

namespace Game::FastTravel
{
    namespace Container = NorvesLib::Core::Container;

    /// 状態機械は各条件を登録順に調べ、最初の空でない理由キーを採用する。
    class IFastTravelCondition
    {
    public:
        /// ファストトラベルの禁止条件を破棄する。
        virtual ~IFastTravelCondition() = default;

        /// 移動を禁止するときは理由キー（例 "fast_travel.blocked.cutscene"）、許可するときは空文字列を返す。
        virtual Container::String GetBlockReasonKey() const = 0;
    };
}

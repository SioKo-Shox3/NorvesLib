// 方向、登録順、ポインタ位置からフォーカス候補を選ぶ。
#pragma once

#include "Container/Span.h"
#include "UI/UiInputTypes.h"

namespace NorvesLib::Core::UI
{
    struct UiFocusNavSettings
    {
        float ConeHalfAngleDegrees = 45.0f; ///< 方向のコーンの半角。境界を含む。
        float OrthogonalWeight = 2.0f;      ///< 直交のずれに掛ける重み。
    };

    /// 状態を持たない。無効な ID は常に除き、minScope を指定する操作はそのスコープ以上を対象とする。
    class UiFocusNavigator
    {
    public:
        /// 同方向の明示リンクを辿り、最初の有効な部品へ移る。リンク切れや無効な部品の循環時は矩形の中心で選ぶ。
        /// 明示リンクで移動先が決まらなければ、指定方向への距離が正で、コーン内（境界を含む）にある候補だけを対象とする。
        /// 中心間の距離と直交ずれの重み付き和が最小の候補を選び、同点なら登録順を優先する。
        /// 現在位置が見つからなければ最初の有効な部品を選び、現在位置から移動先が見つからなければその場に留まる。
        static UiWidgetId FindInDirection(Container::Span<const UiFocusable> items, UiWidgetId current,
                                          UiNavDirection direction, uint32_t minScope, const UiFocusNavSettings& settings = {});
        /// 有効な部品を登録順または逆順で巡回する。現在位置が巡回対象外なら、その順の先頭を返す。
        static UiWidgetId FindNextInOrder(Container::Span<const UiFocusable> items, UiWidgetId current, bool bReverse, uint32_t minScope);
        /// 登録順で最初の有効な部品を返す。対象がなければ無効な ID を返す。
        static UiWidgetId FindFirstEnabled(Container::Span<const UiFocusable> items, uint32_t minScope);
        /// クリップ後の当たり判定が重なる場合は登録順が最後の部品を返す。無効な部品を含めるかは bIncludeDisabled で指定する。
        static UiWidgetId HitTest(Container::Span<const UiFocusable> items, float x, float y, uint32_t minScope, bool bIncludeDisabled);
        /// スコープと有効状態を問わず、ID が一致する最初の部品を返す。該当しなければ nullptr を返す。
        static const UiFocusable* Find(Container::Span<const UiFocusable> items, UiWidgetId id);
    };
} // namespace NorvesLib::Core::UI

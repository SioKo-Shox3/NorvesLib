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

    /// 状態を持たない。スコープが minScope より小さい候補は無いものとして扱う。
    class UiFocusNavigator
    {
    public:
        static UiWidgetId FindInDirection(Container::Span<const UiFocusable> items, UiWidgetId current,
                                          UiNavDirection direction, uint32_t minScope, const UiFocusNavSettings& settings = {});
        static UiWidgetId FindNextInOrder(Container::Span<const UiFocusable> items, UiWidgetId current, bool bReverse, uint32_t minScope);
        static UiWidgetId FindFirstEnabled(Container::Span<const UiFocusable> items, uint32_t minScope);
        static UiWidgetId HitTest(Container::Span<const UiFocusable> items, float x, float y, uint32_t minScope, bool bIncludeDisabled);
        static const UiFocusable* Find(Container::Span<const UiFocusable> items, UiWidgetId id);
    };
} // namespace NorvesLib::Core::UI

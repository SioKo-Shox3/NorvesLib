// 方向、登録順、ポインタ位置からフォーカス候補を選ぶ。
#include "UI/UiFocusNavigator.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Core::UI
{
    namespace
    {
        bool IsInScope(const UiFocusable& item, uint32_t minScope)
        {
            return item.Id != kInvalidUiWidgetId && item.Scope >= minScope;
        }

        const UiFocusable* FindInScope(Container::Span<const UiFocusable> items, UiWidgetId id, uint32_t minScope)
        {
            if (id != kInvalidUiWidgetId)
            {
                for (const UiFocusable& item : items)
                {
                    if (item.Id == id && item.Scope >= minScope)
                    {
                        return &item;
                    }
                }
            }
            return nullptr;
        }

        UiWidgetId GetLink(const UiFocusable& item, UiNavDirection direction)
        {
            switch (direction)
            {
            case UiNavDirection::Up:
                return item.NavUp;
            case UiNavDirection::Down:
                return item.NavDown;
            case UiNavDirection::Left:
                return item.NavLeft;
            case UiNavDirection::Right:
                return item.NavRight;
            }
            return kInvalidUiWidgetId;
        }
    }

    const UiFocusable* UiFocusNavigator::Find(Container::Span<const UiFocusable> items, UiWidgetId id)
    {
        return FindInScope(items, id, 0);
    }

    UiWidgetId UiFocusNavigator::FindFirstEnabled(Container::Span<const UiFocusable> items, uint32_t minScope)
    {
        for (const UiFocusable& item : items)
        {
            if (IsInScope(item, minScope) && item.bEnabled)
            {
                return item.Id;
            }
        }
        return kInvalidUiWidgetId;
    }

    UiWidgetId UiFocusNavigator::FindNextInOrder(Container::Span<const UiFocusable> items, UiWidgetId current,
                                                bool bReverse, uint32_t minScope)
    {
        UiWidgetId first = kInvalidUiWidgetId;
        bool bFoundCurrent = false;
        for (size_t offset = 0; offset < items.size(); ++offset)
        {
            const UiFocusable& item = items[bReverse ? items.size() - 1 - offset : offset];
            if (!IsInScope(item, minScope) || !item.bEnabled)
            {
                continue;
            }
            if (bFoundCurrent)
            {
                return item.Id;
            }
            if (first == kInvalidUiWidgetId)
            {
                first = item.Id;
            }
            bFoundCurrent = item.Id == current;
        }
        return first;
    }

    UiWidgetId UiFocusNavigator::HitTest(Container::Span<const UiFocusable> items, float x, float y,
                                        uint32_t minScope, bool bIncludeDisabled)
    {
        for (auto it = items.rbegin(); it != items.rend(); ++it)
        {
            if (IsInScope(*it, minScope) && (it->bEnabled || bIncludeDisabled) && it->GetHitRect().Contains(x, y))
            {
                return it->Id;
            }
        }
        return kInvalidUiWidgetId;
    }

    UiWidgetId UiFocusNavigator::FindInDirection(Container::Span<const UiFocusable> items, UiWidgetId current,
                                                UiNavDirection direction, uint32_t minScope, const UiFocusNavSettings& settings)
    {
        const UiFocusable* origin = FindInScope(items, current, minScope);
        if (!origin)
        {
            return FindFirstEnabled(items, minScope);
        }

        // 無効な部品同士が循環していても、候補数だけ辿れば幾何による選択に戻れる。
        const UiFocusable* linked = origin;
        for (size_t hop = 0; hop < items.size(); ++hop)
        {
            linked = FindInScope(items, GetLink(*linked, direction), minScope);
            if (!linked)
            {
                break;
            }
            if (linked->bEnabled)
            {
                return linked->Id;
            }
        }

        const float centerX = origin->RectPx.X + origin->RectPx.Width * 0.5f;
        const float centerY = origin->RectPx.Y + origin->RectPx.Height * 0.5f;
        const bool bHorizontal = direction == UiNavDirection::Left || direction == UiNavDirection::Right;
        const float sign = (direction == UiNavDirection::Left || direction == UiNavDirection::Up) ? -1.0f : 1.0f;
        const float halfAngle = std::clamp(settings.ConeHalfAngleDegrees, 0.0f, 89.0f);
        const float coneSlope = std::tan(halfAngle * (std::numbers::pi_v<float> / 180.0f));

        UiWidgetId best = kInvalidUiWidgetId;
        float bestScore = 0.0f;
        bool bBestInCone = false;
        for (const UiFocusable& item : items)
        {
            if (!IsInScope(item, minScope) || !item.bEnabled || item.Id == current)
            {
                continue;
            }
            const float dx = (item.RectPx.X + item.RectPx.Width * 0.5f) - centerX;
            const float dy = (item.RectPx.Y + item.RectPx.Height * 0.5f) - centerY;
            const float primary = sign * (bHorizontal ? dx : dy);
            if (primary <= 0.5f)
            {
                continue;
            }

            const float orth = std::abs(bHorizontal ? dy : dx);
            const bool bInCone = orth <= primary * coneSlope;
            const float score = std::sqrt(dx * dx + dy * dy) + settings.OrthogonalWeight * orth;
            if (best == kInvalidUiWidgetId || (bInCone && !bBestInCone) || (bInCone == bBestInCone && score < bestScore))
            {
                best = item.Id;
                bestScore = score;
                bBestInCone = bInCone;
            }
        }
        return best == kInvalidUiWidgetId ? current : best;
    }
}

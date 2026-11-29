// UI の倍率、アンカーと縦横の並べ方から画面上の矩形を求める。
#include "UI/UiScaleModel.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::UI
{
    namespace
    {
        float NormalizeUserScale(float userScale)
        {
            return userScale > 0.0f && std::isfinite(userScale) ? userScale : 1.0f;
        }
    }

    float UiScaleModel::ComputeUiScale(uint32_t viewportHeightPx, float userScale)
    {
        const float heightRatio = viewportHeightPx == 0 ? 1.0f : viewportHeightPx / kUiReferenceHeightPx;
        return std::clamp(heightRatio * NormalizeUserScale(userScale), kUiScaleMin, kUiScaleMax);
    }

    float UiScaleModel::SnapPx(float value)
    {
        return std::floor(value + 0.5f);
    }

    UiRect UiScaleModel::SnapRect(const UiRect& rect)
    {
        return UiRect::FromEdges(SnapPx(rect.X), SnapPx(rect.Y), SnapPx(rect.Right()), SnapPx(rect.Bottom()));
    }

    void UiScaleModel::SetViewport(uint32_t widthPx, uint32_t heightPx)
    {
        m_ViewportWidth = widthPx;
        m_ViewportHeight = heightPx;
        m_UiScale = ComputeUiScale(m_ViewportHeight, m_UserScale);
    }

    void UiScaleModel::SetUserScale(float userScale)
    {
        m_UserScale = NormalizeUserScale(userScale);
        m_UiScale = ComputeUiScale(m_ViewportHeight, m_UserScale);
    }

    UiRect UiScaleModel::GetViewportRect() const
    {
        return {0, 0, static_cast<float>(m_ViewportWidth), static_cast<float>(m_ViewportHeight)};
    }

    UiRect UiScaleModel::ResolveAnchor(const UiRect& parentPx, const UiAnchor& anchor) const
    {
        const Math::Vector2 anchorMin{parentPx.X + anchor.Min.x * parentPx.Width,
                                      parentPx.Y + anchor.Min.y * parentPx.Height};
        const Math::Vector2 anchorMax{parentPx.X + anchor.Max.x * parentPx.Width,
                                      parentPx.Y + anchor.Max.y * parentPx.Height};
        const Math::Vector2 span = anchorMax - anchorMin;
        const Math::Vector2 size = span + DpToPx(anchor.SizeDp);
        const Math::Vector2 offset = DpToPx(anchor.OffsetDp);
        const float x = anchorMin.x + span.x * anchor.Pivot.x + offset.x - size.x * anchor.Pivot.x;
        const float y = anchorMin.y + span.y * anchor.Pivot.y + offset.y - size.y * anchor.Pivot.y;
        return SnapRect({x, y, size.x, size.y});
    }

    UiRect UiScaleModel::ResolveAnchor(const UiAnchor& anchor) const
    {
        return ResolveAnchor(GetViewportRect(), anchor);
    }

    UiStack::UiStack(const UiScaleModel& scale, const UiRect& containerPx, UiStackAxis axis, const UiStackLayout& layout)
        : m_Axis(axis),
          m_Scale(scale.GetUiScale()),
          m_ContentPx(containerPx.Inset({scale.DpToPx(layout.PaddingDp.Left), scale.DpToPx(layout.PaddingDp.Top),
                                         scale.DpToPx(layout.PaddingDp.Right), scale.DpToPx(layout.PaddingDp.Bottom)})),
          m_SpacingPx(scale.DpToPx(layout.SpacingDp)),
          m_CrossAlign(std::clamp(layout.CrossAlign, 0.0f, 1.0f))
    {
    }

    UiRect UiStack::Next(float mainSizeDp)
    {
        return NextPx(mainSizeDp * m_Scale, m_Axis == UiStackAxis::Vertical ? m_ContentPx.Width : m_ContentPx.Height);
    }

    UiRect UiStack::Next(float mainSizeDp, float crossSizeDp)
    {
        return NextPx(mainSizeDp * m_Scale, crossSizeDp * m_Scale);
    }

    UiRect UiStack::NextPx(float mainSizePx, float crossSizePx)
    {
        const float start = m_CursorPx;
        m_UsedMainPx = start + mainSizePx;
        m_CursorPx = m_UsedMainPx + m_SpacingPx;
        if (m_Axis == UiStackAxis::Vertical)
        {
            const float x = m_ContentPx.X + (m_ContentPx.Width - crossSizePx) * m_CrossAlign;
            return UiScaleModel::SnapRect({x, m_ContentPx.Y + start, crossSizePx, mainSizePx});
        }
        const float y = m_ContentPx.Y + (m_ContentPx.Height - crossSizePx) * m_CrossAlign;
        return UiScaleModel::SnapRect({m_ContentPx.X + start, y, mainSizePx, crossSizePx});
    }

    UiRect UiStack::GetRemaining() const
    {
        UiRect remaining = m_ContentPx;
        if (m_Axis == UiStackAxis::Vertical)
        {
            const float used = std::clamp(m_CursorPx, 0.0f, remaining.Height);
            remaining.Y += used;
            remaining.Height -= used;
        }
        else
        {
            const float used = std::clamp(m_CursorPx, 0.0f, remaining.Width);
            remaining.X += used;
            remaining.Width -= used;
        }
        return UiScaleModel::SnapRect(remaining);
    }

    UiStack MakeVStack(const UiScaleModel& scale, const UiRect& containerPx, const UiStackLayout& layout)
    {
        return UiStack(scale, containerPx, UiStackAxis::Vertical, layout);
    }

    UiStack MakeHStack(const UiScaleModel& scale, const UiRect& containerPx, const UiStackLayout& layout)
    {
        return UiStack(scale, containerPx, UiStackAxis::Horizontal, layout);
    }
} // namespace NorvesLib::Core::UI

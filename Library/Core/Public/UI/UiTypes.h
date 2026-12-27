// UI の矩形、余白、アンカーと描画順を定義する。
#pragma once

#include "Math/Vector2.h"
#include <algorithm>
#include <cstdint>

namespace NorvesLib::Core::UI
{
    struct UiInsets
    {
        float Left = 0.0f;
        float Top = 0.0f;
        float Right = 0.0f;
        float Bottom = 0.0f;

        static constexpr UiInsets Uniform(float v)
        {
            return {v, v, v, v};
        }

        constexpr float Horizontal() const
        {
            return Left + Right;
        }

        constexpr float Vertical() const
        {
            return Top + Bottom;
        }
    };

    /// 画面の左上を原点とし、右と下を正とする px 単位の矩形。
    struct UiRect
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Width = 0.0f;
        float Height = 0.0f;

        constexpr float Right() const
        {
            return X + Width;
        }

        constexpr float Bottom() const
        {
            return Y + Height;
        }

        constexpr bool IsEmpty() const
        {
            return Width <= 0.0f || Height <= 0.0f;
        }

        /// 左辺と上辺を含む半開区間で判定する。
        constexpr bool Contains(float x, float y) const
        {
            return X <= x && x < Right() && Y <= y && y < Bottom();
        }

        static constexpr UiRect FromEdges(float left, float top, float right, float bottom)
        {
            return {left, top, right - left, bottom - top};
        }

        static constexpr UiRect Intersect(const UiRect& a, const UiRect& b)
        {
            UiRect overlap = FromEdges(std::max(a.X, b.X), std::max(a.Y, b.Y),
                                       std::min(a.Right(), b.Right()), std::min(a.Bottom(), b.Bottom()));
            if (overlap.IsEmpty())
            {
                return {overlap.X, overlap.Y, 0.0f, 0.0f};
            }
            return overlap;
        }

        constexpr UiRect Inset(const UiInsets& insets) const
        {
            return {X + insets.Left, Y + insets.Top,
                    std::max(0.0f, Width - insets.Horizontal()), std::max(0.0f, Height - insets.Vertical())};
        }
    };

    struct UiAnchor
    {
        Math::Vector2 Min{0, 0};
        Math::Vector2 Max{0, 0};
        Math::Vector2 Pivot{0, 0};
        Math::Vector2 OffsetDp{0, 0};
        Math::Vector2 SizeDp{0, 0};

        static UiAnchor At(Math::Vector2 point01, Math::Vector2 pivot, Math::Vector2 offsetDp, Math::Vector2 sizeDp)
        {
            return {point01, point01, pivot, offsetDp, sizeDp};
        }

        static UiAnchor Stretch(const UiInsets& marginDp)
        {
            return {{0, 0}, {1, 1}, {0, 0}, {marginDp.Left, marginDp.Top},
                    {-marginDp.Horizontal(), -marginDp.Vertical()}};
        }
    };

    enum class UiLayer : uint8_t
    {
        Hud, Screen, Popup, Toast, Fade
    };

    inline constexpr uint32_t kUiLayerPriorityBase = 1000u;
    inline constexpr uint32_t kUiLayerPriorityStep = 100u;

    /// LayerPriority が 0 付近の文字部品や粒子の板よりも上に UI を描く。
    constexpr uint32_t GetUiLayerPriority(UiLayer layer)
    {
        return kUiLayerPriorityBase + kUiLayerPriorityStep * static_cast<uint32_t>(layer);
    }

    enum class UiDrawCategory : uint8_t
    {
        Surface, Image, Text
    };

    /// 同じ層では面をすべて先に描き、次に絵、最後に文字を描く。
    /// Canvas は SortKey 順に並べ、テクスチャ・サンプラー・シェーダー・合成が同じ板が続くと
    /// 1 つのバッチにまとめるため、層ごとのバッチを UI の atlas と文字の 2 つ前後に抑えられる。
    constexpr uint32_t MakeUiOrderInLayer(UiDrawCategory category, uint32_t sequence)
    {
        return (static_cast<uint32_t>(category) << 24) | (sequence & 0x00FFFFFFu);
    }
} // namespace NorvesLib::Core::UI

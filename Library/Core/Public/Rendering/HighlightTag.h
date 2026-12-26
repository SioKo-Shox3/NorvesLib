// 輪郭で強調する物の分類と、タグの値を検査する関数を定義する。
#pragma once

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /// 輪郭で強調する物の分類。値はマスクの画素へそのまま書く。
    enum class HighlightTag : uint8_t
    {
        /// 強調しない（既定）。
        None = 0,
        /// 操作できる物。
        Interact = 1,
        /// 目標。
        Target = 2,
        /// 目印。
        Landmark = 3
    };

    inline constexpr uint32_t HighlightTagCount = 4;

    /// 列挙の範囲外の値は None に戻す。
    constexpr HighlightTag SanitizeHighlightTag(HighlightTag tag)
    {
        return static_cast<uint32_t>(tag) < HighlightTagCount ? tag : HighlightTag::None;
    }
}

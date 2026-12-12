#pragma once

#include "Container/Span.h"
#include <cstdint>

namespace NorvesLib::Debug
{
    /// デバッグの可視化の種類（表の行と 1 対 1。並びを変えたら表も同じ順に直す）
    enum class VisFlag : uint8_t
    {
        Physics,
        IK,
        Nav,
        Scent,
        Grass,
        Camera,
        Count
    };

    /// 表の 1 行。Id は設定・ログで照合する英語の名前、Label は画面に出す日本語の名前
    struct VisFlagInfo
    {
        VisFlag Flag;
        const char* Id;
        const char* Label;
    };

    /// 可視化の一覧（データ。VisFlag の並びと同じ順で Count 行）
    Core::Container::Span<const VisFlagInfo> GetVisFlagTable();

    /// Id（大文字小文字を区別する）で引く。無ければ nullptr
    const VisFlagInfo* FindVisFlag(const char* id);

    /// 有効な可視化の集合。GameThread で読み書きする。既定は全部無効（既定の画面を変えない）
    class VisFlagSet
    {
    public:
        bool IsEnabled(VisFlag flag) const;
        void SetEnabled(VisFlag flag, bool bEnabled);
        void Toggle(VisFlag flag);
        uint32_t GetMask() const { return m_Mask; }
        /// Count より上のビットは落とす
        void SetMask(uint32_t mask);
        void Reset() { m_Mask = 0; }

    private:
        uint32_t m_Mask = 0;
    };
} // namespace NorvesLib::Debug

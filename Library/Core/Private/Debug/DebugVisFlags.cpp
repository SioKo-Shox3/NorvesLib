#include "Debug/DebugVisFlags.h"
#include "Debug/DebugConfig.h"
#include <cstring>

namespace NorvesLib::Debug
{
    namespace
    {
        constexpr VisFlagInfo kVisFlagTable[] = {
            {VisFlag::Physics, "Physics", "物理の形"},
            {VisFlag::IK, "IK", "IK"},
            {VisFlag::Nav, "Nav", "経路探索"},
            {VisFlag::Scent, "Scent", "匂い"},
            {VisFlag::Grass, "Grass", "草"},
            {VisFlag::Camera, "Camera", "カメラ"},
        };

        static_assert(sizeof(kVisFlagTable) / sizeof(kVisFlagTable[0]) == static_cast<size_t>(VisFlag::Count),
                      "可視化の表の行数が VisFlag::Count と一致しない");

#if NORVES_BUILD_DEVELOPMENT
        constexpr uint32_t kAllFlagsMask = (1u << static_cast<uint32_t>(VisFlag::Count)) - 1u;

        bool IsValidFlag(VisFlag flag)
        {
            return static_cast<uint32_t>(flag) < static_cast<uint32_t>(VisFlag::Count);
        }

        uint32_t ToBit(VisFlag flag)
        {
            return 1u << static_cast<uint32_t>(flag);
        }
#endif
    } // namespace

    Core::Container::Span<const VisFlagInfo> GetVisFlagTable()
    {
        return Core::Container::Span<const VisFlagInfo>(kVisFlagTable,
                                                        sizeof(kVisFlagTable) / sizeof(kVisFlagTable[0]));
    }

    const VisFlagInfo* FindVisFlag(const char* id)
    {
        if (id == nullptr)
        {
            return nullptr;
        }
        for (const VisFlagInfo& info : kVisFlagTable)
        {
            if (std::strcmp(info.Id, id) == 0)
            {
                return &info;
            }
        }
        return nullptr;
    }

    // 可視化の切り替えと判定は開発ビルドに限り、Release では描画を有効にしない。
    bool VisFlagSet::IsEnabled(VisFlag flag) const
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!IsValidFlag(flag))
        {
            return false;
        }
        return (m_Mask & ToBit(flag)) != 0u;
#else
        (void)flag;
        return false;
#endif
    }

    void VisFlagSet::SetEnabled(VisFlag flag, bool bEnabled)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!IsValidFlag(flag))
        {
            return;
        }
        if (bEnabled)
        {
            m_Mask |= ToBit(flag);
        }
        else
        {
            m_Mask &= ~ToBit(flag);
        }
#else
        (void)flag;
        (void)bEnabled;
#endif
    }

    void VisFlagSet::Toggle(VisFlag flag)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!IsValidFlag(flag))
        {
            return;
        }
        m_Mask ^= ToBit(flag);
#else
        (void)flag;
#endif
    }

    void VisFlagSet::SetMask(uint32_t mask)
    {
#if NORVES_BUILD_DEVELOPMENT
        m_Mask = mask & kAllFlagsMask;
#else
        (void)mask;
#endif
    }
} // namespace NorvesLib::Debug

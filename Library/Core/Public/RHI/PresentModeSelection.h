#pragma once

#include <cstdint>

namespace NorvesLib::RHI
{
    /** @brief 描画した画像を画面に表示する方式 */
    enum class PresentMode : uint8_t
    {
        Immediate,  ///< 垂直同期を待たずに表示する。
        Mailbox,    ///< 垂直同期のたびに最新の画像を表示する。
        Fifo,       ///< 垂直同期のたびに受け付けた順に表示する。
        FifoRelaxed ///< 通常は Fifo と同じだが、垂直同期に遅れた画像はすぐに表示する。
    };

    namespace Detail
    {
        /** @brief VSync が有効なら Fifo、無効なら Mailbox、Immediate、Fifo の順に選ぶ。 */
        constexpr PresentMode SelectPresentMode(const PresentMode *availableModes, uint32_t availableModeCount, bool bVSync)
        {
            // Vulkan では常に Fifo を利用できる。
            if (bVSync || availableModes == nullptr || availableModeCount == 0)
            {
                return PresentMode::Fifo;
            }

            PresentMode fallback = PresentMode::Fifo;
            for (uint32_t i = 0; i < availableModeCount; ++i)
            {
                if (availableModes[i] == PresentMode::Mailbox)
                {
                    return PresentMode::Mailbox;
                }
                if (availableModes[i] == PresentMode::Immediate)
                {
                    fallback = PresentMode::Immediate;
                }
            }
            return fallback;
        }
    } // namespace Detail
} // namespace NorvesLib::RHI

#pragma once

#include "RHITypes.h"

namespace NorvesLib::RHI
{
    /** @brief スワップチェーンの作成時に希望する HDR 表示方式 */
    enum class HdrMode : uint8_t
    {
        Off,   ///< SDR のみを使う。
        Auto,  ///< scRGB、HDR10、SDR の順に選ぶ。
        ScRGB, ///< scRGB が使えなければ SDR を選ぶ。
        HDR10  ///< HDR10 が使えなければ SDR を選ぶ。
    };

    /** @brief 提示面の候補となる形式、色空間、伝達関数の組み合わせ */
    struct PresentationSurfaceCandidate
    {
        Format SurfaceFormat = Format::UNKNOWN;
        PresentationColorSpace ColorSpace = PresentationColorSpace::Unknown;
        PresentationTransfer Transfer = PresentationTransfer::Unknown;
    };

    inline constexpr uint32_t kNoPresentationSurface = UINT32_MAX;

    namespace Detail
    {
        /** @brief 選んだ候補の添字を返す。選べる候補がなければ kNoPresentationSurface を返す。 */
        inline uint32_t ChoosePresentationSurface(const PresentationSurfaceCandidate *candidates,
                                                  uint32_t candidateCount, HdrMode mode) noexcept
        {
            if (candidates == nullptr || candidateCount == 0)
            {
                return kNoPresentationSurface;
            }

            // SDR はどのモードでも同じ優先順で選ぶ。
            struct Preference
            {
                Format SurfaceFormat;
                HdrMode Mode;
            };
            constexpr Preference preferences[] = {
                {Format::R16G16B16A16_FLOAT, HdrMode::ScRGB},
                {Format::R10G10B10A2_UNORM, HdrMode::HDR10},
                {Format::B8G8R8A8_SRGB, HdrMode::Off},
                {Format::R8G8B8A8_SRGB, HdrMode::Off},
                {Format::B8G8R8A8_UNORM, HdrMode::Off},
                {Format::R8G8B8A8_UNORM, HdrMode::Off}};

            for (const auto &preferred : preferences)
            {
                if (preferred.Mode != HdrMode::Off && mode != HdrMode::Auto && mode != preferred.Mode)
                {
                    continue;
                }

                for (uint32_t i = 0; i < candidateCount; ++i)
                {
                    const auto &candidate = candidates[i];
                    if (candidate.SurfaceFormat == preferred.SurfaceFormat &&
                        IsSupportedPresentationSurface({candidate.ColorSpace, candidate.Transfer}, candidate.SurfaceFormat))
                    {
                        return i;
                    }
                }
            }
            return kNoPresentationSurface;
        }
    } // namespace Detail
} // namespace NorvesLib::RHI

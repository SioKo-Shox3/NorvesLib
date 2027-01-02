#pragma once

// 液体の生成指定を解釈し、単体の焼き付けに必要な引数を補う。
#include "Container/StringView.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    struct FluidLiquidFrameReport;

    namespace Detail
    {
        struct CookOptions;

        [[nodiscard]] bool IsFluidLiquidGenerate(Core::Container::AnsiStringView generate);
        [[nodiscard]] bool ParseFluidLiquidThreads(Core::Container::AnsiStringView value, uint32_t& threads);
        [[nodiscard]] const char* ApplyFluidLiquidDefaults(CookOptions& options);
        void PrintFluidLiquidFrame(const FluidLiquidFrameReport& frame);
    } // namespace Detail
} // namespace NorvesLib::Tools::AssetCook

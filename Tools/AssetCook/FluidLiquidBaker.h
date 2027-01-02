#pragma once

// 液体の記述から速度付きのメッシュ列を作り、各コマの計算結果を通知する。
#include "MeshSequenceCooker.h"

#include <cstddef>
#include <functional>

namespace NorvesLib::Tools::AssetCook
{
    struct FluidLiquidFrameReport
    {
        uint32_t Index;
        double Seconds;
        size_t ParticleCount;
        uint32_t VertexCount;
        uint32_t TriangleCount;
        size_t SourceTriangleCount;
        uint64_t OutputBytes; // このコマの表の行と、末尾の余白を含む本体の長さ。
    };

    using FluidLiquidFrameCallback = std::function<void(const FluidLiquidFrameReport&)>;

    /// threads は 1〜64。0 なら機械の並列数。結果のバイトはスレッドの数に依らない。
    /// 成功したときだけ out を置き換える。
    [[nodiscard]] bool BakeFluidLiquidSpecFile(const std::filesystem::path& specPath, uint32_t threads,
                                               const FluidLiquidFrameCallback& onFrame, MeshSequenceCookResult& out,
                                               Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook

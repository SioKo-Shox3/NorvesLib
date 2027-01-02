// 煙の記述から、再生用の連番画像とその読み取りに必要な値を作る。
#pragma once

#include "FluidFlipbookSpec.h"

namespace NorvesLib::Thread
{
    class JobSystem;
}

namespace NorvesLib::Tools::AssetCook
{
    // 左上から行順に、行末に余白を入れず RGB 各 8 ビットで並べる。
    struct FluidFlipbookImage
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        Core::Container::VariableArray<uint8_t> Rgb;
    };

    struct FluidFlipbookResult
    {
        FluidFlipbookImage DensityTemperature;
        FluidFlipbookImage Motion;
        float MotionScaleX = 0.0f;
        float MotionScaleY = 0.0f;
        float FramesPerSecond = 0.0f;
        double DensityMax = 0.0;
        double TemperatureMax = 0.0;
        uint64_t Steps = 0;
        uint32_t MaxPressureIterations = 0;

        // 範囲を超えた画素数。
        uint64_t ClippedDensity = 0;
        uint64_t ClippedTemperature = 0;
        // 今か次の再生コマで密度の画素値が 1 以上の画素だけを数える。両軸で超えても 1 画素とする。
        uint64_t ClippedMotion = 0;
    };

    // 読み取り済みの記述を使う。jobs がなければ直列で計算し、成功時だけ out を置き換える。
    [[nodiscard]] bool BakeFluidFlipbook(const FluidFlipbookSpec& spec, Thread::JobSystem* jobs,
                                         FluidFlipbookResult& out, Core::Container::AnsiString& error);
}

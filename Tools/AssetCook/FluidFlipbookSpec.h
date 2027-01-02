// 2 次元の煙と連番画像の配置を記述する版 1 の入力。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>
#include <limits>

namespace NorvesLib::Tools::AssetCook
{
    struct FluidFlipbookSpec
    {
        static constexpr const char* Format = "norves.fluid_flipbook";
        static constexpr uint32_t Version = 1;

        enum class Boundary : uint8_t
        {
            Open,
            Wall
        };

        struct Pair
        {
            double X = 0.0;
            double Y = 0.0;
        };

        // 高さはコマの縦横比から決まる。左下を原点とし、右と上を正とする。
        struct DomainSpec
        {
            double WidthMeters = 0.0;
            Boundary Left = Boundary::Open;
            Boundary Right = Boundary::Open;
            Boundary Bottom = Boundary::Open;
            Boundary Top = Boundary::Open;
        };

        // コマ 0 は助走の終了時点。コマ間隔は再生時間をコマ数で割った値。
        struct TimeSpec
        {
            double DurationSeconds = 0.0;
            double WarmupSeconds = 0.0;
            // 仮の値。刻みの上限と流れの速さに応じて刻みを調整する係数。
            double MaxStepSeconds = 1.0 / 60.0;
            double Cfl = 1.0;
        };

        struct AtlasSpec
        {
            uint32_t Columns = 0;
            uint32_t Rows = 0;
            uint32_t FrameCount = 0;
            uint32_t FrameWidth = 0;
            uint32_t FrameHeight = 0;
            uint32_t CellsPerPixel = 2; // 仮の値
        };

        struct NoiseSpec
        {
            double Amount = 0.0;
            double ScaleMeters = 1.0; // 無効時も 0 で割らないための仮の値
            double Rate = 0.0;
        };

        struct Source
        {
            Pair CenterMeters;
            double RadiusMeters = 0.0;
            double EdgeSoftness = 0.5; // 仮の値
            double StartSeconds = 0.0;
            // 省略時だけ、計算の終了まで出続ける。
            double EndSeconds = std::numeric_limits<double>::infinity();
            double DensityRate = 0.0;
            double TemperatureRate = 0.0;
            Pair VelocityMps;
            double VelocityRate = 0.0;
            NoiseSpec Noise;
        };

        struct BuoyancySpec
        {
            double TemperatureMps2 = 0.0;
            double DensityMps2 = 0.0;
        };

        struct VorticitySpec
        {
            double Confinement = 0.0;
        };

        struct TurbulenceSpec
        {
            double StrengthMps2 = 0.0;
            double ScaleMeters = 1.0; // 無効時も 0 で割らないための仮の値
            double Rate = 0.0;
        };

        struct DissipationSpec
        {
            double DensityRate = 0.0;
            double TemperatureRate = 0.0;
            double VelocityRate = 0.0;
        };

        // 圧力計算の収束条件は仮の値。
        struct PressureSpec
        {
            double Tolerance = 0.0001;
            uint32_t MaxIterations = 4000;
        };

        struct LoopSpec
        {
            bool bEnabled = false;
            uint32_t BlendFrames = 0;

            // 1 コマだけ混ぜると、煙の飛びが先頭と次のコマの間に移るだけになる。
            static constexpr uint32_t MinBlendFrames(uint32_t frameCount)
            {
                return frameCount == 1 ? 1 : 2;
            }
        };

        // 0 の欄は焼き付け時に自動で決める。
        struct OutputSpec
        {
            double DensityMax = 0.0;
            double TemperatureMax = 0.0;
            Pair MotionScale;
            double EdgeFade = 0.0;
        };

        Core::Container::AnsiString Name;
        uint32_t Seed = 0;
        DomainSpec Domain;
        TimeSpec Time;
        AtlasSpec Atlas;
        Core::Container::VariableArray<Source> Sources;
        BuoyancySpec Buoyancy;
        VorticitySpec Vorticity;
        TurbulenceSpec Turbulence;
        DissipationSpec Dissipation;
        PressureSpec Pressure;
        LoopSpec Loop;
        OutputSpec Output;
    };

    // 先頭の BOM は任意。失敗時は out を保ち、最初の誤りを欄の名前とともに返す。
    [[nodiscard]] bool ParseFluidFlipbookSpec(Core::Container::Span<const uint8_t> utf8, FluidFlipbookSpec& out,
                                              Core::Container::AnsiString& error);
}

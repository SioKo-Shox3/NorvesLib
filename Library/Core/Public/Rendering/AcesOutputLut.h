// 線形 RGB の EXR を読み、ACES 2.0 の SDR 用変換表で表示用の色に変える。
#pragma once

#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    // 各行の画素を左から順に、1 画素につき R、G、B、A の順で格納する。
    struct RgbaFloatImage
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        Container::VariableArray<float> Values;
    };

    struct Rgba8Image
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t RowPitchBytes = 0;
        Container::VariableArray<uint8_t> Pixels;
    };

    // 各格子点に表示用の線形 RGB を格納する。格子の座標は R、G、B の順に進む。
    struct AcesOutputLut
    {
        uint32_t Size = 0;
        float ShaperOffset = 0.0f;
        float ShaperMax = 0.0f;
        Container::VariableArray<float> Values;
    };

    // UTF-8 のパスから SDR 用の LUT を読む。失敗した場合は outLut を変更しない。
    bool LoadAcesOutputLut(const char* path, AcesOutputLut& outLut);

    // シーンの線形 RGB を 1 画素分、表示用の線形 RGB に変換する。未読み込みの LUT では黒を返す。
    void ApplyAcesOutputLut(const AcesOutputLut& lut, const float sceneLinear[3], float outDisplayLinear[3]);

    // 線形の 1 成分を 0〜1 に収め、sRGB の符号化値を丸めずに返す。
    double EncodeSrgb(double linear);

    // RGB に露出の倍率を掛けて LUT を適用し、8 ビットの sRGB に変換する。A は 255 に固定する。
    // LUT や画像の寸法、配列の長さが不正なら空の画像を返す。
    Rgba8Image ToDisplayLdr(const AcesOutputLut& lut, const RgbaFloatImage& sceneLinear, float exposure);

    // UTF-8 のパスから EXR の最初のパートを読む。R、G、B は必須で、A がなければ 1 とする。
    // 1 画素に複数のサンプルを持つ Deep EXR は扱わない。失敗した場合は outImage を変更しない。
    bool ReadExrRgba(const char* path, RgbaFloatImage& outImage);
} // namespace NorvesLib::Core::Rendering

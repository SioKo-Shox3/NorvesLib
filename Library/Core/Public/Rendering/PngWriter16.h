// グレー・RGB・RGBA の 16bit・8bit の PNG を、行のフィルタ 0 と zlib の圧縮で作って書く。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    // PNG の色の形（IHDR の color type: Gray = 0、Rgb = 2、Rgba = 6）。
    enum class PngColorType : uint8_t
    {
        Gray,
        Rgb,
        Rgba
    };

    // PNG のバイト列をメモリへ作る。行 0 が画像の上。samples は width × height × (Gray なら 1、Rgb なら 3、Rgba なら 4) 個。
    // 署名 → IHDR（圧縮 0・フィルタ 0・インターレース 0）→ IDAT 1 つ（各行の先頭にフィルタ 0、16bit はビッグエンディアン）→ IEND。
    // 同じ入力からは同じバイトになる（時刻などのチャンクを入れない）。入力が無効なときはログを出して false。
    bool EncodePng16(uint32_t width, uint32_t height, PngColorType colorType,
                     const uint16_t* samples, size_t sampleCount, Container::VariableArray<uint8_t>& outPng);
    bool EncodePng8(uint32_t width, uint32_t height, PngColorType colorType,
                    const uint8_t* samples, size_t sampleCount, Container::VariableArray<uint8_t>& outPng);

    // 上と同じバイト列を path へ（同じ場所の一時ファイルに書いてから置き換えて）書く。
    bool WritePng16(const Container::String& path, uint32_t width, uint32_t height, PngColorType colorType,
                    const uint16_t* samples, size_t sampleCount);
    bool WritePng8(const Container::String& path, uint32_t width, uint32_t height, PngColorType colorType,
                   const uint8_t* samples, size_t sampleCount);
}

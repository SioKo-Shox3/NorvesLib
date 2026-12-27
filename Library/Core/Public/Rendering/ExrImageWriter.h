// 任意の名前・任意のチャンネル数の float32 と half の EXR を、一時ファイルから置き換えて書く。
#pragma once

#include "Container/String.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    // EXR のチャンネルの画素の型。入力はどちらも float で渡し、Half は書き出し器が半精度へ変える。
    enum class ExrPixelType : uint8_t
    {
        Float32,
        Half
    };

    // EXR の 1 チャンネル分の入力。
    struct ExrImageChannel
    {
        const char* Name = nullptr;          // EXR のチャンネル名（1〜31 文字の印字できる ASCII）
        ExrPixelType Type = ExrPixelType::Float32;
        const float* Pixels = nullptr;       // 先頭の画素の値。行 0 が画像の上
        size_t PixelStride = 1;              // 次の画素までの float の数（RGBA の並びから 1 チャンネルを取るなら 4）
    };

    // path へ（同じ場所の一時ファイル <path>.<pid>.<seq>.tmp に書いてから置き換えて）EXR を書く。
    // 走査線の部品 1 つ・ZIP・走査線 16 行のブロック・data window と display window は画像の全体。
    // チャンネルは渡した順で受け取り、ファイルの中の並びは TinyEXR が名前の順に並べる。
    // 値の有限性は確かめない。入力が無効なとき・書けなかったときはログを出して false（一時ファイルは消す）。
    bool WriteExrImage(const Container::String& path, uint32_t width, uint32_t height,
                       const ExrImageChannel* channels, uint32_t channelCount);
}

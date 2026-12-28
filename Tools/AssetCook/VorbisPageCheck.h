#pragma once

#include "Container/Span.h"
#include "Container/String.h"

#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    inline constexpr char VorbisOpenFailed[] =
        "audio_vorbis_open_failed: Ogg Vorbis を開けません。ページの破損、データの途切れ、複数のストリーム、"
        "末尾の余分なバイト、未対応の設定が考えられます。";

    /// 全ページの終了位置を、パケットの長さから数えたフレーム数と照合する。
    /// oggBytes には CreateVorbisDecoder が受け入れたバイト列を渡す。
    [[nodiscard]] bool ValidateVorbisPagePositions(Core::Container::Span<const uint8_t> oggBytes,
                                                  Core::Container::AnsiString& outError);
}

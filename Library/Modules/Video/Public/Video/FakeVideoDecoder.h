#pragma once

#include "Video/IVideoDecoder.h"

namespace NorvesLib::Modules::Video
{
    /// AV1 のデコーダを持たない構成で、再生の流れと表示を確かめるための模様を出力する。
    [[nodiscard]] Core::Container::TUniquePtr<IVideoDecoder> CreateFakeVideoDecoder(const VideoDecoderOptions& options);
} // namespace NorvesLib::Modules::Video

#pragma once

#include "Video/IVideoDecoder.h"

namespace NorvesLib::Modules::Video
{
    /// dav1d で 10 ビットの YUV420 映像を復号する AV1 デコーダを作る。
    [[nodiscard]] Core::Container::TUniquePtr<IVideoDecoder> CreateDav1dVideoDecoder(const VideoDecoderOptions& options);
} // namespace NorvesLib::Modules::Video

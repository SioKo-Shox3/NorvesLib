#pragma once

#include "Asset/CookedVideoFormat.h"
#include "VideoFrameHashes.h"

namespace NorvesLib::Tools::AssetCook
{
    /// 検査済みの NVVID を最後まで復号し、成功したときだけ表示順に各面のハッシュを返す。
    [[nodiscard]] bool ValidateVideoDecode(const Core::Asset::CookedVideoData& video,
                                           Core::Container::VariableArray<VideoFrameHash>& outHashes,
                                           Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook

#pragma once

#include "Asset/CookedFurMaterialFormat.h"
#include "Container/Span.h"
#include "Delegate/Delegate.h"

namespace NorvesLib::Tools::AssetCook
{
    struct FurMaterialTextureSource
    {
        Core::Container::AnsiString Format;
        uint64_t CookedHash = 0;
        Core::Container::VariableArray<uint8_t> NvtexBytes;
    };

    // 正規化済みの論理パスから、同じ variant の cook 済みテクスチャを取得する。
    using FurMaterialTextureResolver = Core::Delegate<bool, const Core::Container::AnsiString&,
                                                      FurMaterialTextureSource&, Core::Container::AnsiString&>;

    struct FurMaterialCookResult
    {
        Core::Container::VariableArray<uint8_t> NvmatBytes;
        uint64_t SourceHash = 0;
        Core::Asset::FurMaterialDesc Material;
    };

    [[nodiscard]] bool CookFurMaterialToNvmat(Core::Container::Span<const uint8_t> json,
                                             const FurMaterialTextureResolver& resolve,
                                             FurMaterialCookResult& out, Core::Container::AnsiString& error);
}

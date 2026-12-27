#pragma once

#include "Asset/CookedFurMaterialFormat.h"
#include "Container/Span.h"

namespace NorvesLib::Core::Asset
{
    // 失敗時は out を既定値に戻し、読み取れたキーと理由を outError に返す。
    [[nodiscard]] bool ParseFurMaterialJson(Container::Span<const uint8_t> utf8, FurMaterialDesc& out,
                                            Container::AnsiString& outError);

    // CookedHash は保存しない。読み直して値が一致した場合だけ outUtf8 に結果を返す。
    [[nodiscard]] bool WriteFurMaterialJson(const FurMaterialDesc& desc, Container::VariableArray<uint8_t>& outUtf8,
                                            Container::AnsiString& outError);
} // namespace NorvesLib::Core::Asset

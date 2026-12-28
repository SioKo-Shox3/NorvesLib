#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    struct PackVerifyReport
    {
        size_t PackCount = 0;
        size_t EntryCount = 0;
        size_t ManifestCount = 0;
        size_t ReferenceCount = 0;
        Core::Container::VariableArray<Core::Container::AnsiString> Failures;
    };

    // 配布フォルダ以下のパックとマニフェストを調べ、失敗した場合も件数と理由を返す。
    [[nodiscard]] bool VerifyPackDirectory(const std::filesystem::path& dir, PackVerifyReport& report);

    // --verify-pack を処理した場合は終了コードを設定し、ほかのコマンドなら false を返す。
    [[nodiscard]] bool RunPackVerifyCommand(int argc, const char* const* argv, int& exitCode);
} // namespace NorvesLib::Tools::AssetCook

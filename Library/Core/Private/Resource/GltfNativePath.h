#pragma once
#include "Platform/PlatformString.h"
#include "Text/UnicodeText.h"
#include <filesystem>

namespace NorvesLib::Core::Gltf
{
    // UTF-8 の String と AssetCook と共有する native path 層の変換は、この 2 関数に集約する。
    // native path 層では std::filesystem::path でパスを組み立てる。
    [[nodiscard]] inline std::filesystem::path MakeNativeSourcePath(const Container::String& utf8Path)
    {
        Container::WideString wide;
        if (!Platform::Utf8ToWide(utf8Path, wide))
        {
            return {};
        }

        // 埋め込まれた NUL を残し、IsValidNativeSourcePath で拒否できるようにする。
        return std::filesystem::path(wide.begin(), wide.end());
    }

    [[nodiscard]] inline bool NativeSourcePathToUtf8(const std::filesystem::path& path, Container::String& outUtf8)
    {
        const auto& native = path.native();
        return Platform::WideToUtf8(native.data(), native.size(), outUtf8);
    }

    // 空locatorは自己完結入力の互換用。NULと不正Unicodeはfile APIへ渡す前に拒否する。
    [[nodiscard]] inline bool IsValidNativeSourcePath(const std::filesystem::path& path)
    {
        const auto& native = path.native();
        const Container::Span<const std::filesystem::path::value_type> units{native.data(), native.size()};
        bool bNoNul = true;
        const bool bValid = TextDetail::ForEachUnicodeScalar(units,
                                                             [&](uint32_t scalar)
                                                             {
                                                                 bNoNul = bNoNul && scalar != 0;
                                                             });
        return bValid && bNoNul;
    }
} // namespace NorvesLib::Core::Gltf

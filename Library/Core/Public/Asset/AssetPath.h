#pragma once

#include "Container/String.h"
#include "Container/StringView.h"
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    /**
     * @brief 文字列の操作だけで正規化したアセットパス。
     *
     * 相対パスと Assets/ で始まる入力は、マニフェストの検索に使う論理パスになる。
     * 先頭に並ぶ Assets 要素はすべて除く。結果が空になる場合やドライブ名で始まる場合は無効とする。
     * 返された論理パスをもう一度正規化しても、同じ論理パスになる。
     * 絶対パスは解決済みのパスだけを持ち、論理パスにはしない。
     * ファイルの有無は調べない。
     */
    class AssetPath
    {
    public:
        enum class PathKind : uint8_t
        {
            Invalid,
            Logical,
            Absolute
        };

        AssetPath() = default;

        static AssetPath Normalize(Container::AnsiStringView input, Container::AnsiStringView assetRoot = {});
        static AssetPath Normalize(const char *input, const char *assetRoot = "");
        static AssetPath Invalid(const Container::AnsiString &originalPath = {});

        [[nodiscard]] bool IsValid() const noexcept { return m_bValid; }
        [[nodiscard]] bool IsAbsolute() const noexcept { return m_Kind == PathKind::Absolute; }
        [[nodiscard]] bool HasLogicalPath() const noexcept { return m_bValid && !m_LogicalPath.empty(); }
        [[nodiscard]] bool HasResolvedPath() const noexcept { return m_bValid && !m_ResolvedPath.empty(); }
        [[nodiscard]] PathKind GetKind() const noexcept { return m_Kind; }

        [[nodiscard]] const Container::AnsiString &GetOriginalPath() const noexcept { return m_OriginalPath; }
        [[nodiscard]] const Container::AnsiString &GetLogicalPath() const noexcept { return m_LogicalPath; }
        [[nodiscard]] const Container::AnsiString &GetResolvedPath() const noexcept { return m_ResolvedPath; }

    private:
        bool m_bValid = false;
        PathKind m_Kind = PathKind::Invalid;
        Container::AnsiString m_OriginalPath;
        Container::AnsiString m_LogicalPath;
        Container::AnsiString m_ResolvedPath;
    };
}

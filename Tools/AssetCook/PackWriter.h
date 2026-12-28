#pragma once

#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    // ストリーミングする資産のパックで、各エントリの先頭をそろえる大きさ（バイト）。
    inline constexpr uint32_t PackAlignment = 4096;

    // 書き手への指定。パックの索引には解決後の圧縮方式だけを記録する。
    enum class PackCompression
    {
        Default,
        None,
        Zstd
    };

    [[nodiscard]] bool ResolvePackCompression(PackCompression compression, Core::Asset::AssetPackageFourCC type,
                                              Core::Asset::AssetPackageCompression& out);

    // 名前と中身は呼び出し側が所有し、配置の計算から書き込みが終わるまで変更しない。
    struct PackWriterEntry
    {
        Core::Container::AnsiStringView Name;
        Core::Asset::AssetPackageFourCC Type = 0;
        Core::Container::Span<const uint8_t> Payload; // 圧縮前の中身
        PackCompression Compression = PackCompression::Default;
    };

    struct PackLayout
    {
        struct EntryStorage
        {
            PackWriterEntry Source; // 書き込み時に入力順と参照先を照合する。
            Core::Asset::AssetPackageCompression ResolvedCompression = Core::Asset::AssetPackageCompression::None;
            Core::Container::VariableArray<uint8_t> Compressed; // Zstd の表とフレーム

            [[nodiscard]] Core::Container::Span<const uint8_t> StoredBytes() const
            {
                if (ResolvedCompression == Core::Asset::AssetPackageCompression::Zstd)
                {
                    return Compressed;
                }
                return Source.Payload;
            }
        };

        Core::Container::VariableArray<uint8_t> Prefix;         // ファイル先頭から最初の中身の直前まで
        Core::Container::VariableArray<uint64_t> DataOffsets;   // 入力順の開始位置
        Core::Container::VariableArray<uint64_t> PayloadHashes; // 入力順のハッシュ
        Core::Container::VariableArray<Core::Asset::AssetPackageEntryLocation> Locations; // 入力順の読み戻し情報
        Core::Container::VariableArray<EntryStorage> Storage;
        uint64_t PackageSize = 0;
    };

    bool BuildPackLayout(Core::Container::Span<const PackWriterEntry> entries, uint32_t alignment,
                         PackLayout& out, Core::Container::AnsiString& error);

    // 書き込みには配置を計算したときと同じエントリを同じ順序で渡す。
    bool WritePackBytes(Core::Container::Span<const PackWriterEntry> entries, const PackLayout& layout,
                        Core::Container::Span<uint8_t> out, Core::Container::AnsiString& error);

    bool WritePackFile(const std::filesystem::path& path, Core::Container::Span<const PackWriterEntry> entries,
                       const PackLayout& layout, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook

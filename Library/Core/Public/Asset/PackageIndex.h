#pragma once

#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    struct PackageIndexEntry
    {
        Container::AnsiString Name;
        AssetPackageFourCC Type = 0;
        AssetPackageCompression Compression = AssetPackageCompression::None;
        uint64_t DataOffset = 0;
        // 保存したバイト数。Zstd では表のヘッダ、全レコード、全フレームを含む。
        uint64_t StoredSize = 0;
        // 展開後のバイト数。無圧縮では StoredSize と等しい。
        uint64_t UncompressedSize = 0;
        // 圧縮の有無にかかわらず、DataOffset から StoredSize バイト分の FNV-1a 64 ビット値。
        uint64_t PayloadHash = AssetPackageFormatV1::ZeroSizePayloadHash;

        [[nodiscard]] AssetPackageEntryLocation GetLocation() const noexcept
        {
            return {Compression, DataOffset, StoredSize, UncompressedSize};
        }
    };

    enum class PackageIndexBuildStatus : uint8_t
    {
        Success,
        PrefixTooShort,
        InvalidHeader,
        InvalidTable,
        DuplicateEntry
    };

    // パッケージ先頭のメタデータを所有し、名前と種別からエントリを検索する。
    class PackageIndex
    {
    public:
        // 96 バイトのヘッダを検証し、必要な先頭サイズを返す。不正または不足時は 0。
        // 実際のファイルサイズとの照合は Build が行う。読み込む前にも実サイズと比較する。
        [[nodiscard]] static uint64_t GetRequiredPrefixSize(Container::Span<const uint8_t> headerBytes) noexcept;

        // ペイロードを読まずに索引を作る。失敗した場合 out は変更しない。
        [[nodiscard]] static PackageIndexBuildStatus Build(Container::Span<const uint8_t> prefixBytes,
                                                           uint64_t packageFileSize,
                                                           PackageIndex& out);

        [[nodiscard]] bool Find(Container::AnsiStringView name, AssetPackageFourCC type, PackageIndexEntry& out) const;
        [[nodiscard]] size_t GetEntryCount() const noexcept;

        // 範囲外なら nullptr。返したポインタは索引の再代入または破棄まで有効。
        [[nodiscard]] const PackageIndexEntry* GetEntry(size_t index) const noexcept;

    private:
        struct Bucket
        {
            uint64_t Hash = 0;
            size_t EntryIndexPlusOne = 0;
        };

        Container::VariableArray<PackageIndexEntry> m_Entries;
        Container::VariableArray<Bucket> m_Buckets;
    };
} // namespace NorvesLib::Core::Asset

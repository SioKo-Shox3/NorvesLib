#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core::Asset
{
    [[nodiscard]] bool IsValidPackageEntrySize(uint16_t minorVersion, AssetPackageCompression compression,
                                               uint64_t storedSize, uint64_t uncompressedSize) noexcept;

    /** @brief 展開後の範囲に重なるフレームを、エントリ先頭からの位置で管理する。 */
    class PackageChunkTable
    {
    public:
        struct Range
        {
            size_t First = 0;
            size_t Count = 0;
            uint64_t StoredOffset = 0;
            size_t StoredSize = 0;
        };

        /** @brief ヘッダを含む表のバイト数を返す。ヘッダが不正なら 0 を返す。 */
        [[nodiscard]] static size_t GetRequiredSize(AssetBlob::ByteSpan header,
                                                    const AssetPackageEntryLocation& location) noexcept;

        /** @brief エントリ先頭の表を検証する。表に続くフレームは参照しない。 */
        [[nodiscard]] static Container::TUniquePtr<PackageChunkTable> Parse(
            AssetBlob::ByteSpan bytes, const AssetPackageEntryLocation& location) noexcept;

        [[nodiscard]] bool GetRange(uint64_t offset, size_t size, Range& out) const noexcept;

        /** @brief 指定範囲に重なるフレームを先頭から順に連結したバイト列から、要求された部分を取り出す。 */
        [[nodiscard]] bool Decompress(uint64_t offset, size_t size, AssetBlob::ByteSpan frames,
                                      uint8_t* dst) const noexcept;

    private:
        PackageChunkTable() = default;

        uint32_t m_ChunkSize = 0;
        uint64_t m_UncompressedSize = 0;
        // 各フレームの先頭と、最後のフレームの終端を並べる。
        Container::VariableArray<uint64_t> m_Offsets;
    };

    /** @brief 表を含む保存バイト全体から展開済みの Blob を作る。失敗時は無効な Blob を返す。 */
    [[nodiscard]] AssetBlob DecompressPackageEntry(AssetBlob::ByteSpan stored,
                                                  const AssetPackageEntryLocation& location) noexcept;
} // namespace NorvesLib::Core::Asset

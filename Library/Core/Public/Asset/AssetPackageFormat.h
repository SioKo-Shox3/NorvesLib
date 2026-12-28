#pragma once

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    /**
     * @brief 資産の読み込み時に行う検証の方針。
     */
    enum class AssetVerifyMode : uint8_t
    {
        /**
         * @brief バイト列のハッシュは行わず、索引の構造とマニフェストの cooked_hash と索引の PayloadHash の一致だけを検証する。
         * Release の既定。ビルド時に全検証を済ませていることを前提とする。
         */
        None,
        /**
         * @brief None の検証に加え、エントリの中身を初めて読んだときに 1 回ハッシュして検証する。開発構成の既定。
         * 同じパッケージ（パス・大きさ・更新時刻）の索引がキャッシュにある間は検証結果を再利用し、
         * 中身が索引と一致しなかったエントリは読み直さずに失敗を返す。
         */
        IndexOnly,
        /** @brief 開くたびに対象のエントリを 1 回ハッシュして検証する。 */
        Full
    };

    /** @brief ビルド構成に応じた読み込み時の検証方針を返す。 */
    [[nodiscard]] constexpr AssetVerifyMode GetDefaultAssetVerifyMode() noexcept
    {
#if defined(NORVES_BUILD_RELEASE) && NORVES_BUILD_RELEASE
        return AssetVerifyMode::None;
#else
        return AssetVerifyMode::IndexOnly;
#endif
    }

    namespace AssetVerifyCounterInternal
    {
#if defined(NORVES_BUILD_DEVELOPMENT) && NORVES_BUILD_DEVELOPMENT
        inline thread_local uint64_t AssetVerifyHashedBytes = 0;
#endif
    }

    /** @brief このスレッドで検証のためにハッシュしたバイト数を返す。開発構成以外では常に 0。 */
    [[nodiscard]] inline uint64_t GetAssetVerifyHashedBytesOnThisThread() noexcept
    {
#if defined(NORVES_BUILD_DEVELOPMENT) && NORVES_BUILD_DEVELOPMENT
        return AssetVerifyCounterInternal::AssetVerifyHashedBytes;
#else
        return 0;
#endif
    }

    /** @brief このスレッドの検証用ハッシュのバイト数を 0 に戻す。開発構成以外では何もしない。 */
    inline void ResetAssetVerifyHashedBytesOnThisThread() noexcept
    {
#if defined(NORVES_BUILD_DEVELOPMENT) && NORVES_BUILD_DEVELOPMENT
        AssetVerifyCounterInternal::AssetVerifyHashedBytes = 0;
#endif
    }

    using AssetPackageFourCC = uint32_t;

    [[nodiscard]] constexpr AssetPackageFourCC MakeAssetPackageFourCC(char a, char b, char c, char d) noexcept
    {
        return static_cast<AssetPackageFourCC>(static_cast<uint8_t>(a)) |
               (static_cast<AssetPackageFourCC>(static_cast<uint8_t>(b)) << 8) |
               (static_cast<AssetPackageFourCC>(static_cast<uint8_t>(c)) << 16) |
               (static_cast<AssetPackageFourCC>(static_cast<uint8_t>(d)) << 24);
    }

    [[nodiscard]] constexpr uint64_t ComputeAssetPackagePayloadHash(const uint8_t *data, size_t size) noexcept;

    enum class AssetPackageCompression : uint32_t
    {
        /** @brief 無圧縮。v1.0 と v1.1 で元のバイト列をそのまま保存する。 */
        None = 0,
        /** @brief v1.1 でチャンクごとに独立した zstd フレームを保存する。無圧縮のエントリと混在できる。 */
        Zstd = 1
    };

    /** @brief エントリの圧縮方式と、パッケージ先頭からの保存位置、保存時と展開後のバイト数。 */
    struct AssetPackageEntryLocation
    {
        AssetPackageCompression Compression = AssetPackageCompression::None;
        uint64_t DataOffset = 0;
        uint64_t StoredSize = 0;
        uint64_t UncompressedSize = 0;
    };

    namespace AssetPackageFormatV1
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'P', 'K', 'G', 'v', '1', '\0'};
        inline constexpr size_t MagicSize = sizeof(Magic);

        inline constexpr uint16_t VersionMajor = 1;
        inline constexpr uint16_t VersionMinor = 0;
        inline constexpr uint16_t VersionMinorCompressed = 1;
        inline constexpr uint32_t EndianMarker = 0x01020304u;
        inline constexpr uint32_t MinimumAlignment = 8;

        inline constexpr uint64_t Fnv1a64OffsetBasis = 14695981039346656037ull;
        inline constexpr uint64_t Fnv1a64Prime = 1099511628211ull;
        inline constexpr uint64_t ZeroSizePayloadHash = Fnv1a64OffsetBasis;

        inline constexpr AssetPackageFourCC RawEntryType = MakeAssetPackageFourCC('R', 'a', 'w', ' ');
        inline constexpr const char *RawEntryName = "__raw__";

        inline constexpr size_t HeaderSize = 96;
        inline constexpr size_t EntryRecordSize = 64;

        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;              // uint8[8]
            inline constexpr size_t HeaderSize = 8;         // uint32
            inline constexpr size_t VersionMajor = 12;      // uint16
            inline constexpr size_t VersionMinor = 14;      // uint16
            inline constexpr size_t EndianMarker = 16;      // uint32
            inline constexpr size_t EntryRecordSize = 20;   // uint32
            inline constexpr size_t PackageSize = 24;       // uint64
            inline constexpr size_t EntryCount = 32;        // uint32
            inline constexpr size_t Flags = 36;             // uint32, reserved zero
            inline constexpr size_t EntryTableOffset = 40;  // uint64
            inline constexpr size_t EntryTableSize = 48;    // uint64
            inline constexpr size_t NameTableOffset = 56;   // uint64
            inline constexpr size_t NameTableSize = 64;     // uint64
            inline constexpr size_t BlobDataOffset = 72;    // uint64
            inline constexpr size_t Alignment = 80;         // uint32
            inline constexpr size_t Reserved0 = 84;         // uint32, reserved zero
            inline constexpr size_t Reserved1 = 88;         // uint64, reserved zero
        }

        namespace EntryOffset
        {
            inline constexpr size_t NameOffset = 0;         // uint64, absolute package offset
            inline constexpr size_t NameSize = 8;           // uint32
            inline constexpr size_t Type = 12;              // uint32 FourCC
            inline constexpr size_t Compression = 16;       // uint32
            inline constexpr size_t Flags = 20;             // uint32, reserved zero
            inline constexpr size_t DataOffset = 24;        // uint64, absolute package offset
            inline constexpr size_t StoredSize = 32;        // uint64
            inline constexpr size_t UncompressedSize = 40;  // uint64
            inline constexpr size_t PayloadHash = 48;       // uint64, FNV-1a over stored payload bytes
            inline constexpr size_t Reserved0 = 56;         // uint64, reserved zero
        }
    }

    /**
     * @brief NVPKG v1.1 の Zstd エントリの保存形式。表の整数はすべてリトルエンディアン。
     *
     * パッケージ先頭から DataOffset バイトの位置に表のヘッダを置き、直後に ChunkCount 件の
     * レコードを展開順に並べる。ChunkSize は展開後の 1 チャンクのバイト数で、64 KiB 以上 1 MiB 以下の 2 の累乗。
     * ChunkCount は UncompressedSize を ChunkSize で割って端数を切り上げた値とする。
     * UncompressedSize が 0 なら ChunkCount は 0 で、表のヘッダだけを保存する。
     *
     * 各レコードの CompressedOffset は表のヘッダ先頭を起点とするバイト位置。
     * 最初のフレームは TableHeaderSize + ChunkCount × ChunkRecordSize の位置から始まり、
     * 各チャンクの独立した zstd フレームが表の順に隙間なく続く。
     * 最後のレコードの CompressedOffset と CompressedSize の和が StoredSize になる。
     * 各フレームは展開すると ChunkSize バイトになり、最後だけは残りのバイト数に合わせて短くできる。
     * PayloadHash は表のヘッダからフレームまで、保存した StoredSize バイト全体の FNV-1a 64 ビット値。
     */
    namespace AssetPackageZstdFormat
    {
        inline constexpr uint32_t MinimumChunkSize = 64 * 1024;
        inline constexpr uint32_t MaximumChunkSize = 1024 * 1024;
        inline constexpr uint32_t DefaultChunkSize = 256 * 1024;
        inline constexpr size_t TableHeaderSize = 16;
        inline constexpr size_t ChunkRecordSize = 16;

        namespace TableHeaderOffset
        {
            inline constexpr size_t ChunkSize = 0;  // uint32
            inline constexpr size_t ChunkCount = 4; // uint32
            inline constexpr size_t Reserved = 8;   // uint64、予約値は 0
        } // namespace TableHeaderOffset

        namespace ChunkRecordOffset
        {
            inline constexpr size_t CompressedOffset = 0; // uint64
            inline constexpr size_t CompressedSize = 8;   // uint32、フレームのバイト数
            inline constexpr size_t Reserved = 12;        // uint32、予約値は 0
        } // namespace ChunkRecordOffset
    } // namespace AssetPackageZstdFormat

    [[nodiscard]] constexpr uint64_t ComputeAssetPackagePayloadHash(const uint8_t *data, size_t size) noexcept
    {
        uint64_t hash = AssetPackageFormatV1::Fnv1a64OffsetBasis;
        for (size_t index = 0; index < size; ++index)
        {
            hash ^= static_cast<uint64_t>(data[index]);
            hash *= AssetPackageFormatV1::Fnv1a64Prime;
        }
        return hash;
    }

    /** @brief 検証用のハッシュを計算し、開発構成では処理したバイト数をこのスレッドのカウンタに加える。 */
    [[nodiscard]] inline uint64_t HashAssetPayloadForVerify(const uint8_t* data, size_t size) noexcept
    {
#if defined(NORVES_BUILD_DEVELOPMENT) && NORVES_BUILD_DEVELOPMENT
        AssetVerifyCounterInternal::AssetVerifyHashedBytes += static_cast<uint64_t>(size);
#endif
        return ComputeAssetPackagePayloadHash(data, size);
    }
}

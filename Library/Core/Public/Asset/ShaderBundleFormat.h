#pragma once

#include <cstddef>
#include <cstdint>

/**
 * @brief 配布用シェーダーバンドル（shaders.nvspv）の NVSPV v0 形式。
 *
 * すべての数値をリトルエンディアンで記録し、ヘッダ、索引、名前の表、SPIR-V の本体の順に並べる。
 * 項目名は UTF-8 の `<file>|<stage>|<entry>` で、file はシェーダーディレクトリからの相対パス（区切りは /）とする。
 * 索引は項目名のバイト列の昇順に並べる。名前の表の直後と各 SPIR-V の直後は 4 バイト境界まで 0 で埋める。
 * 同じ入力から常に同じバイト列を得るため、生成時刻やビルド環境の絶対パスは記録しない。
 *
 * マジック、版、エンディアンの印、ヘッダや索引 1 件のバイト数が規定値と異なる場合、
 * または記録されたファイルサイズが実際と異なる場合は、バンドルを受け付けない。
 * 索引、名前、SPIR-V の範囲がファイルの外に出る場合、SPIR-V のバイト数が 4 の倍数でない場合、
 * または SPIR-V 本体の FNV-1a64 が索引の値と一致しない場合も、バンドルを受け付けない。
 */
namespace NorvesLib::Core::Asset::ShaderBundleFormatV0
{
    inline constexpr uint8_t Magic[] = {'N', 'V', 'S', 'P', 'V', 'v', '0', '\0'}; // ファイル先頭の識別子
    inline constexpr size_t MagicSize = sizeof(Magic); // 末尾の 0 を含む識別子のバイト数

    inline constexpr uint16_t VersionMajor = 0;           // 形式のメジャー版
    inline constexpr uint16_t VersionMinor = 0;           // 形式のマイナー版
    inline constexpr uint32_t EndianMarker = 0x01020304u; // バイト順を確かめる印

    inline constexpr uint64_t Fnv1a64OffsetBasis = 14695981039346656037ull; // FNV-1a64 の標準初期値（鍵の 1 回目）
    inline constexpr uint64_t Fnv1a64Prime = 1099511628211ull;              // 各バイトの処理で掛ける素数
    inline constexpr uint64_t KeySecondSeed = Fnv1a64OffsetBasis ^ 0x9E3779B97F4A7C15ull; // 鍵の 2 回目の初期値

    inline constexpr size_t SpirvAlignment = 4;         // SPIR-V の開始位置をそろえるバイト数
    inline constexpr uint32_t SpirvMagic = 0x07230203u; // SPIR-V 先頭の識別子
    inline constexpr char EntryNameSeparator = '|';     // 項目名の各欄を区切る文字

    inline constexpr size_t HeaderSize = 96;      // ヘッダのバイト数
    inline constexpr size_t IndexRecordSize = 64; // 索引 1 件のバイト数

    // ヘッダの先頭から各欄までのバイト数。
    namespace HeaderOffset
    {
        inline constexpr size_t Magic = 0;                 // uint8[8] ファイルの識別子
        inline constexpr size_t HeaderSize = 8;            // uint32 ヘッダのバイト数
        inline constexpr size_t VersionMajor = 12;         // uint16 形式のメジャー版
        inline constexpr size_t VersionMinor = 14;         // uint16 形式のマイナー版
        inline constexpr size_t EndianMarker = 16;         // uint32 バイト順の印
        inline constexpr size_t IndexRecordSize = 20;      // uint32 索引 1 件のバイト数
        inline constexpr size_t FileSize = 24;             // uint64 ファイル全体のバイト数
        inline constexpr size_t EntryCount = 32;           // uint32 索引の件数
        inline constexpr size_t Reserved0 = 36;            // uint32 予約欄（0）
        inline constexpr size_t IndexOffset = 40;          // uint64 ファイル先頭から索引までの位置
        inline constexpr size_t StringTableOffset = 48;    // uint64 ファイル先頭から名前の表までの位置
        inline constexpr size_t StringTableSize = 56;      // uint64 末尾の埋めを除いた名前の表のバイト数
        inline constexpr size_t ToolchainFingerprint = 64; // uint64 コンパイラの版を表す文字列の FNV-1a64
        inline constexpr size_t VariantFingerprint = 72;   // uint64 変体の指紋を表す文字列の FNV-1a64
        inline constexpr size_t PayloadOffset = 80;        // uint64 ファイル先頭から最初の SPIR-V までの位置
        inline constexpr size_t Reserved1 = 88;            // uint64 予約欄（0）
    }

    // 索引 1 件の先頭から各欄までのバイト数。
    namespace IndexRecordOffset
    {
        inline constexpr size_t NameOffset = 0;   // uint32 名前の表の先頭から項目名までの位置
        inline constexpr size_t NameSize = 4;     // uint32 項目名のバイト数
        inline constexpr size_t KeyHi = 8;        // uint64 鍵の上位 64 ビット（標準初期値で計算）
        inline constexpr size_t KeyLo = 16;       // uint64 鍵の下位 64 ビット（KeySecondSeed で計算）
        inline constexpr size_t SpirvOffset = 24; // uint64 ファイル先頭から SPIR-V 本体までの位置
        inline constexpr size_t SpirvSize = 32;   // uint64 SPIR-V 本体のバイト数
        inline constexpr size_t SpirvFnv = 40;    // uint64 SPIR-V 本体の FNV-1a64
        inline constexpr size_t Reserved = 48;    // uint64[2] 予約欄（両方とも 0）
    }

    static_assert(HeaderOffset::Reserved1 + 8 == HeaderSize);
    static_assert(IndexRecordOffset::Reserved + 16 == IndexRecordSize);
    static_assert(HeaderSize % SpirvAlignment == 0);
}

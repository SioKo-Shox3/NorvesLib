#pragma once

#include <cstddef>
#include <cstdint>

/**
 * @brief 配布用シェーダーバンドル（shaders.nvspv）の NVSPV v0.1 形式。
 *
 * すべての数値をリトルエンディアンで記録し、ヘッダ、索引、名前の表、SPIR-V の本体の順に並べる。
 * 項目名は UTF-8 の `<file>|<stage>|<entry>` で、file はシェーダーディレクトリからの相対パス（区切りは /）とする。
 * 索引は変体の指紋の数値、次いで項目名のバイト列の順で昇順に並べ、同じ変体内での名前の重複を禁止する。
 * 名前の表には索引順に各項目の名前を置き、表の末尾を 4 バイト境界まで 0 で埋める。
 * SPIR-V は索引順に初めて現れた本体だけを隙間なく置き、バイト列が一致する項目は同じ本体を指す。
 * 同じ入力から常に同じバイト列を得るため、生成時刻やビルド環境の絶対パスは記録しない。
 *
 * マジック、版の上位と下位の各番号、エンディアンの印、ヘッダや索引 1 件のバイト数が規定値と異なる場合、
 * または記録されたファイルサイズが実際と異なる場合は、バンドルを受け付けない。
 * 読み込み時に索引の順序、変体の数、各領域の範囲と SPIR-V の 4 バイト境界を検査する。
 * 項目を引くときに本体の形式と FNV-1a64 を検査し、破損した項目は返さない。
 */
namespace NorvesLib::Core::Asset::ShaderBundleFormatV0
{
    inline constexpr uint8_t Magic[] = {'N', 'V', 'S', 'P', 'V', 'v', '0', '\0'}; // ファイル先頭の識別子
    inline constexpr size_t MagicSize = sizeof(Magic); // 末尾の 0 を含む識別子のバイト数

    inline constexpr uint16_t VersionMajor = 0;           // 形式のメジャー版
    inline constexpr uint16_t VersionMinor = 1;           // 形式のマイナー版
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
        inline constexpr size_t VariantCount = 36;         // uint32 索引に現れる変体の指紋の種類数
        inline constexpr size_t IndexOffset = 40;          // uint64 ファイル先頭から索引までの位置
        inline constexpr size_t StringTableOffset = 48;    // uint64 ファイル先頭から名前の表までの位置
        inline constexpr size_t StringTableSize = 56;      // uint64 末尾の埋めを除いた名前の表のバイト数
        inline constexpr size_t ToolchainFingerprint = 64; // uint64 コンパイラの版を表す文字列の FNV-1a64
        inline constexpr size_t Reserved0 = 72;            // uint64 予約欄（0）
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
        inline constexpr size_t VariantFingerprint = 48; // uint64 この項目の変体の指紋を表す文字列の FNV-1a64
        inline constexpr size_t Reserved = 56;    // uint64 予約欄（0）
    }

    static_assert(HeaderOffset::VariantCount + 4 == HeaderOffset::IndexOffset);
    static_assert(HeaderOffset::Reserved0 + 8 == HeaderOffset::PayloadOffset);
    static_assert(HeaderOffset::Reserved1 + 8 == HeaderSize);
    static_assert(IndexRecordOffset::VariantFingerprint + 8 == IndexRecordOffset::Reserved);
    static_assert(IndexRecordOffset::Reserved + 8 == IndexRecordSize);
    static_assert(HeaderSize % SpirvAlignment == 0);
}

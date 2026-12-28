#pragma once

// NVVID v0 は AV1 動画をフレーム単位で読み出すための形式。
// ファイル = ヘッダ + 索引 + ペイロード。整数はすべてリトルエンディアン。
#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    namespace CookedVideoFormatV0
    {
        inline constexpr uint8_t Magic[] =
        {
            'N', 'V', 'V', 'I', 'D', 'v', '0', '\0'
        };
        inline constexpr size_t MagicSize = sizeof(Magic);
        inline constexpr uint16_t VersionMajor = 0;
        inline constexpr uint16_t VersionMinor = 0;
        inline constexpr uint32_t EndianMarker = 0x01020304u;
        inline constexpr uint32_t HeaderSize = 256;
        inline constexpr uint32_t FrameRecordSize = 24;
        inline constexpr uint32_t MaxFrameCount = 1048576;
        inline constexpr uint32_t MaxDimension = 8192;
        inline constexpr uint32_t MaxAudioPathLength = 128;
        inline constexpr int64_t MaxAudioOffsetMicroseconds = 3600000000LL;
        inline constexpr uint32_t FrameFlagKeyframe = 1u;
        inline constexpr AssetPackageFourCC EntryType = MakeAssetPackageFourCC('V', 'i', 'd', '0');
        inline constexpr char ManifestFormat[] = "nvvid.v0.av1.yuv420p10";

        // 対応する映像形式と H.273 の色指定。
        inline constexpr AssetPackageFourCC CodecFourCC = MakeAssetPackageFourCC('A', 'V', '0', '1');
        inline constexpr uint16_t BitDepth = 10;
        inline constexpr uint16_t ChromaFormat = 1;             // 4:2:0
        inline constexpr uint8_t ColorPrimaries = 1;           // BT.709
        inline constexpr uint8_t TransferCharacteristics = 13; // 区分的 sRGB
        inline constexpr uint8_t MatrixCoefficients = 1;       // BT.709
        inline constexpr uint8_t ColorRange = 0;               // 限定レンジ

        /// ヘッダ先頭から各欄までのバイト数。
        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;                    // 形式の識別子。
            inline constexpr size_t HeaderSize = 8;               // ヘッダのバイト数。
            inline constexpr size_t VersionMajor = 12;            // メジャー版。
            inline constexpr size_t VersionMinor = 14;            // マイナー版。
            inline constexpr size_t EndianMarker = 16;            // バイト順の識別値。
            inline constexpr size_t Flags = 20;                   // v0 では全ビットが 0。
            inline constexpr size_t FileSize = 24;                // ファイル全体のバイト数。
            inline constexpr size_t PayloadHash = 32;             // ペイロードの FNV-1a64。
            inline constexpr size_t IndexHash = 40;               // この欄を 0 としたヘッダと索引の FNV-1a64。
            inline constexpr size_t FrameIndexOffset = 48;        // ヘッダ直後の索引の開始位置。
            inline constexpr size_t PayloadOffset = 56;           // 索引直後のペイロードの開始位置。
            inline constexpr size_t PayloadSize = 64;             // ペイロードのバイト数。
            inline constexpr size_t FrameCount = 72;              // 索引の件数。
            inline constexpr size_t FrameRecordSize = 76;         // 索引 1 件のバイト数。
            inline constexpr size_t Width = 80;                   // 映像の幅（画素）。
            inline constexpr size_t Height = 84;                  // 映像の高さ（画素）。
            inline constexpr size_t FpsNumerator = 88;            // 約分済みのフレームレートの分子。
            inline constexpr size_t FpsDenominator = 92;          // 同じく分母。
            inline constexpr size_t CodecFourCC = 96;             // コーデックの識別子。
            inline constexpr size_t BitDepth = 100;               // 成分ごとのビット数。
            inline constexpr size_t ChromaFormat = 102;           // 色差のサンプリング方式。
            inline constexpr size_t ColorPrimaries = 104;         // 原色。
            inline constexpr size_t TransferCharacteristics = 105; // 伝達特性。
            inline constexpr size_t MatrixCoefficients = 106;     // 色変換の行列係数。
            inline constexpr size_t ColorRange = 107;             // 信号の値域。
            inline constexpr size_t AudioPathLength = 108;        // パスのバイト数。0 は音声なし。
            inline constexpr size_t AudioOffsetMicroseconds = 112; // 映像に対する音声のずれ。
            inline constexpr size_t Reserved = 120;               // 予約領域の 8 バイトはすべて 0。
            inline constexpr size_t AudioLogicalPath = 128;       // 印字可能な ASCII の論理パス。残りは 0。
        } // namespace HeaderOffset

        /// 索引の各レコードの先頭からのバイト数。
        namespace FrameRecordOffset
        {
            inline constexpr size_t Pts = 0;     // 表示時刻を表すコマ番号。
            inline constexpr size_t Offset = 8;  // ファイル先頭からのバイト位置。
            inline constexpr size_t Size = 16;   // 符号化したフレームのバイト数。
            inline constexpr size_t Flags = 20;  // AV1 のヘッダでキーフレームと確認できた場合だけビット 0 を立てる。残りは 0。
        } // namespace FrameRecordOffset

        static_assert(HeaderOffset::Magic + MagicSize == HeaderOffset::HeaderSize);
        static_assert(HeaderOffset::IndexHash + sizeof(uint64_t) == HeaderOffset::FrameIndexOffset);
        static_assert(HeaderOffset::Reserved + sizeof(uint64_t) == HeaderOffset::AudioLogicalPath);
        static_assert(HeaderOffset::AudioLogicalPath + MaxAudioPathLength == HeaderSize);
        static_assert(FrameRecordOffset::Flags + sizeof(uint32_t) == FrameRecordSize);
    } // namespace CookedVideoFormatV0

    /// NVVID の読み込み結果。検査で最初に見つかった異常を返す。
    enum class CookedVideoParseStatus : uint8_t
    {
        Success,                // 検査に成功した。
        InvalidBlob,            // 入力が無効。
        EmptyBlob,              // 入力が空。
        HeaderTooSmall,         // ヘッダが途中で切れている。
        BadMagic,               // 識別子が一致しない。
        UnsupportedVersion,     // 未対応の版。
        EndianMismatch,         // バイト順の識別値が異なる。
        HeaderSizeMismatch,     // ヘッダの長さが異なる。
        UnknownFlags,           // 未定義のヘッダフラグがある。
        ReservedFieldNonZero,   // 予約領域に 0 以外の値がある。
        FileSizeMismatch,       // ファイルの長さが一致しない。
        RecordSizeMismatch,     // 索引 1 件の長さが異なる。
        FrameCountOutOfRange,   // フレーム数が範囲外。
        SectionOutOfRange,      // 索引かペイロードの範囲が不正。
        UnsupportedCodec,       // 未対応のコーデック。
        UnsupportedPixelFormat, // 未対応のビット深度か色差形式。
        UnsupportedColor,       // 未対応の色指定。
        InvalidDimensions,      // 幅か高さが範囲外。
        InvalidFrameRate,       // フレームレートが正の既約分数でない。
        InvalidAudioReference,  // 音声のパスか時間のずれが不正。
        IndexHashMismatch,      // ヘッダと索引のハッシュが一致しない。
        InvalidFrameIndex,      // フレームの時刻、範囲、フラグのいずれかが不正。
        PayloadHashMismatch,    // ペイロードのハッシュが一致しない。
    };

    /// 索引の 1 件。ペイロード内のフレームは索引順に隙間なく並ぶ。
    struct CookedVideoFrame
    {
        uint64_t Pts = 0;       // 先頭は 0。1 増えると FpsDenominator / FpsNumerator 秒進む。
        uint64_t Offset = 0;    // NVVID 先頭からのバイト位置。
        uint32_t Size = 0;      // フレームのバイト数。
        bool bKeyframe = false; // AV1 のヘッダで復号を開始できると確認できたか。先頭でも未確認なら false。
    };

    /// ペイロードを読み込まずに取得できる動画情報。
    struct CookedVideoInfo
    {
        uint64_t FileSize = 0;              // NVVID 全体のバイト数。
        uint64_t PayloadHash = 0;           // ペイロードの FNV-1a64。
        uint64_t PayloadOffset = 0;         // ペイロード先頭のバイト位置。
        uint64_t PayloadSize = 0;           // ペイロードのバイト数。
        uint32_t Width = 0;                 // 幅（画素）。
        uint32_t Height = 0;                // 高さ（画素）。
        uint32_t FpsNumerator = 0;          // フレームレートの分子。
        uint32_t FpsDenominator = 0;        // フレームレートの分母。
        AssetPackageFourCC CodecFourCC = 0; // 映像コーデック。
        uint16_t BitDepth = 0;              // 成分ごとのビット数。
        uint16_t ChromaFormat = 0;          // 色差のサンプリング方式。
        uint8_t ColorPrimaries = 0;         // 原色。
        uint8_t TransferCharacteristics = 0; // 伝達特性。
        uint8_t MatrixCoefficients = 0;     // 色変換の行列係数。
        uint8_t ColorRange = 0;             // 信号の値域。
        Container::AnsiString AudioLogicalPath; // NVAUD の論理パス。空なら音声なし。
        /// 正なら映像開始から音声を遅らせ、負なら音声の先頭を飛ばす。単位はマイクロ秒。
        int64_t AudioOffsetMicroseconds = 0;
        Container::VariableArray<CookedVideoFrame> Frames; // 表示時刻の昇順に並ぶ索引。

        /// 連続するフレームを一括で読む開始位置とバイト数を返す。0 件か範囲外なら出力を変えない。
        [[nodiscard]] bool TryGetFrameRange(size_t firstFrame, size_t frameCount,
                                            uint64_t& outOffset, uint64_t& outSize) const noexcept;
    };

    /// ファイル全体と検査済みの動画情報。
    struct CookedVideoData
    {
        AssetBlob SourceBlob; // フレームの参照先を所有する。
        CookedVideoInfo Info; // ヘッダと索引の内容。

        /// 指定したフレームのバイト列を借りる。範囲外なら空を返す。
        [[nodiscard]] Container::Span<const uint8_t> GetFrameBytes(size_t frame) const noexcept;
    };

    /// ヘッダと索引の読み込み結果。
    struct CookedVideoIndexParseResult
    {
        CookedVideoParseStatus Status = CookedVideoParseStatus::InvalidBlob;
        CookedVideoInfo Info; // 成功時だけ有効。

        /// ヘッダと索引の検査に成功したか。
        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedVideoParseStatus::Success;
        }
    };

    /// ファイル全体の読み込み結果。
    struct CookedVideoParseResult
    {
        CookedVideoParseStatus Status = CookedVideoParseStatus::InvalidBlob;
        CookedVideoData Video; // 成功時だけ有効。

        /// ペイロードを含む検査に成功したか。
        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == CookedVideoParseStatus::Success;
        }
    };

    /// ペイロード全体の FNV-1a64 を計算する。
    [[nodiscard]] constexpr uint64_t ComputeCookedVideoPayloadHash(Container::Span<const uint8_t> payload) noexcept
    {
        return ComputeAssetPackagePayloadHash(payload.data(), payload.size());
    }

    /// ヘッダと索引の範囲 [0, PayloadOffset) を渡す。IndexHash 欄は 0 とみなして FNV-1a64 を計算する。
    [[nodiscard]] uint64_t ComputeCookedVideoIndexHash(Container::Span<const uint8_t> headerAndIndex) noexcept;

    /// 先頭の 256 バイトを検査し、成功時にヘッダと索引の合計バイト数を返す。
    [[nodiscard]] CookedVideoParseStatus TryGetCookedVideoIndexSize(
        Container::Span<const uint8_t> headerBytes, uint64_t& outSize);

    /// ヘッダと索引だけを検査し、後続のバイトは読まない。
    /// 呼び出し側で実際のファイル全体のバイト数と Info.FileSize を照合すること。
    [[nodiscard]] CookedVideoIndexParseResult ParseCookedVideoIndex(Container::Span<const uint8_t> headerAndIndex);

    /// ファイル全体の長さとペイロードのハッシュも検査し、成功時に元のバイト列を保持する。
    [[nodiscard]] CookedVideoParseResult ParseCookedVideo(AssetBlob sourceBlob);
} // namespace NorvesLib::Core::Asset

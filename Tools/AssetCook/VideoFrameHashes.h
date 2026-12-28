#pragma once

// NVVFH v0 は復号した動画の各面のハッシュを表示順に記録する。整数はすべてリトルエンディアン。
#include "Asset/AssetPackageFormat.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Tools::AssetCook
{
    namespace VideoFrameHashFormatV0
    {
        inline constexpr uint8_t Magic[] = {'N', 'V', 'V', 'F', 'H', 'v', '0', '\0'};
        inline constexpr size_t MagicSize = sizeof(Magic);
        inline constexpr uint16_t VersionMajor = 0;
        inline constexpr uint16_t VersionMinor = 0;
        inline constexpr uint32_t HeaderSize = 48;
        inline constexpr uint32_t FrameRecordSize = 24;
        inline constexpr Core::Asset::AssetPackageFourCC EntryType = Core::Asset::MakeAssetPackageFourCC('V', 'f', 'h', '0');

        /// ヘッダの先頭から各欄までのバイト数。
        namespace HeaderOffset
        {
            inline constexpr size_t Magic = 0;
            inline constexpr size_t HeaderSize = 8;
            inline constexpr size_t VersionMajor = 12;
            inline constexpr size_t VersionMinor = 14;
            inline constexpr size_t FrameCount = 16;
            inline constexpr size_t FrameRecordSize = 20;
            inline constexpr size_t Width = 24;
            inline constexpr size_t Height = 28;
            inline constexpr size_t NvvidHash = 32; // NVPKG の索引にある Vid0 のハッシュ。
            inline constexpr size_t Reserved = 40;  // 8 バイトすべて 0。
        }

        /// 各フレームの記録の先頭から各面のハッシュまでのバイト数。
        namespace FrameRecordOffset
        {
            inline constexpr size_t Y = 0;
            inline constexpr size_t U = 8;
            inline constexpr size_t V = 16;
        }

        static_assert(HeaderOffset::Magic + MagicSize == HeaderOffset::HeaderSize);
        static_assert(HeaderOffset::Reserved + sizeof(uint64_t) == HeaderSize);
        static_assert(FrameRecordOffset::V + sizeof(uint64_t) == FrameRecordSize);
    }

    /// Y・U・V の面ごとに FNV-1a64 を初期値から計算する。初期値と素数は ComputeAssetPackagePayloadHash と同じ。
    /// 左上から行ごとに有効な画素だけを左から右へ読み、行末の余白は含めない。
    /// 1 標本はリトルエンディアンの 16 ビットで、下位 10 ビットに値を入れ、上位 6 ビットは 0 とする。
    struct VideoFrameHash
    {
        uint64_t Y = 0;
        uint64_t U = 0;
        uint64_t V = 0;
    };

    struct VideoFrameHashes
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint64_t NvvidHash = 0;
        Core::Container::VariableArray<VideoFrameHash> Frames;
    };

    /// 表示順のハッシュと、ヘッダ・索引を含む NVVID 全体の FNV-1a64 を記録する。
    [[nodiscard]] bool BuildVideoFrameHashes(Core::Container::Span<const VideoFrameHash> frames,
                                             uint32_t width, uint32_t height, uint64_t nvvidHash,
                                             Core::Container::VariableArray<uint8_t>& outBytes,
                                             Core::Container::AnsiString& outError);

    /// ヘッダと全体の長さを検査し、成功したときだけ読み取り結果を返す。
    [[nodiscard]] bool ParseVideoFrameHashes(Core::Container::Span<const uint8_t> bytes, VideoFrameHashes& outHashes);

    /// 同名の Vid0 と Vfh0 をこの順で無圧縮で格納する。マニフェストと再生が参照するのは Vid0 だけ。
    [[nodiscard]] bool BuildVideoPackage(Core::Container::AnsiStringView entryName,
                                         Core::Container::Span<const uint8_t> nvvidBytes,
                                         Core::Container::Span<const uint8_t> frameHashBytes,
                                         Core::Container::VariableArray<uint8_t>& outBytes,
                                         uint64_t& outNvvidHash, Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook

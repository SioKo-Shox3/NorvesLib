#include "VideoFrameHashes.h"

#include "Asset/CookedVideoFormat.h"
#include "PackWriter.h"

#include <cstring>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::AnsiStringView;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using namespace VideoFrameHashFormatV0;
        namespace Video = Core::Asset::CookedVideoFormatV0;

        template<typename T>
        void WriteLe(uint8_t* dest, T value)
        {
            for (size_t i = 0; i < sizeof(T); ++i)
            {
                dest[i] = static_cast<uint8_t>(value >> (8 * i));
            }
        }

        template<typename T>
        T ReadLe(const uint8_t* source)
        {
            uint64_t value = 0;
            for (size_t i = 0; i < sizeof(T); ++i)
            {
                value |= static_cast<uint64_t>(source[i]) << (8 * i);
            }
            return static_cast<T>(value);
        }

        bool TryGetByteSize(size_t count, uint32_t width, uint32_t height, size_t& outSize)
        {
            if (width == 0 || width > Video::MaxDimension || height == 0 || height > Video::MaxDimension ||
                count == 0 || count > Video::MaxFrameCount || count > (SIZE_MAX - HeaderSize) / FrameRecordSize)
            {
                return false;
            }
            outSize = HeaderSize + count * FrameRecordSize;
            return true;
        }

        bool ReadHeader(Span<const uint8_t> bytes, VideoFrameHashes& hashes, uint32_t& count)
        {
            const uint8_t* data = bytes.data();
            if (!data || bytes.size() < HeaderSize ||
                std::memcmp(data + HeaderOffset::Magic, Magic, MagicSize) != 0 ||
                ReadLe<uint32_t>(data + HeaderOffset::HeaderSize) != HeaderSize ||
                ReadLe<uint16_t>(data + HeaderOffset::VersionMajor) != VersionMajor ||
                ReadLe<uint16_t>(data + HeaderOffset::VersionMinor) != VersionMinor ||
                ReadLe<uint32_t>(data + HeaderOffset::FrameRecordSize) != FrameRecordSize ||
                ReadLe<uint64_t>(data + HeaderOffset::Reserved) != 0)
            {
                return false;
            }

            count = ReadLe<uint32_t>(data + HeaderOffset::FrameCount);
            hashes.Width = ReadLe<uint32_t>(data + HeaderOffset::Width);
            hashes.Height = ReadLe<uint32_t>(data + HeaderOffset::Height);
            hashes.NvvidHash = ReadLe<uint64_t>(data + HeaderOffset::NvvidHash);
            size_t size = 0;
            return TryGetByteSize(count, hashes.Width, hashes.Height, size) && size == bytes.size();
        }
    } // namespace

    bool BuildVideoFrameHashes(Span<const VideoFrameHash> frames, uint32_t width, uint32_t height,
                               uint64_t nvvidHash, VariableArray<uint8_t>& outBytes, AnsiString& outError)
    {
        outError.clear();
        size_t size = 0;
        if (!frames.data() || !TryGetByteSize(frames.size(), width, height, size) || size > outBytes.max_size())
        {
            outError = "フレームハッシュの配列、フレーム数、動画の幅または高さが不正です。";
            return false;
        }

        VariableArray<uint8_t> bytes(size);
        uint8_t* data = bytes.data();
        std::memcpy(data + HeaderOffset::Magic, Magic, MagicSize);
        WriteLe(data + HeaderOffset::HeaderSize, HeaderSize);
        WriteLe(data + HeaderOffset::VersionMajor, VersionMajor);
        WriteLe(data + HeaderOffset::VersionMinor, VersionMinor);
        WriteLe(data + HeaderOffset::FrameCount, static_cast<uint32_t>(frames.size()));
        WriteLe(data + HeaderOffset::FrameRecordSize, FrameRecordSize);
        WriteLe(data + HeaderOffset::Width, width);
        WriteLe(data + HeaderOffset::Height, height);
        WriteLe(data + HeaderOffset::NvvidHash, nvvidHash);
        WriteLe(data + HeaderOffset::Reserved, uint64_t{0});

        uint8_t* record = data + HeaderSize;
        for (const auto& frame : frames)
        {
            WriteLe(record + FrameRecordOffset::Y, frame.Y);
            WriteLe(record + FrameRecordOffset::U, frame.U);
            WriteLe(record + FrameRecordOffset::V, frame.V);
            record += FrameRecordSize;
        }
        outBytes = std::move(bytes);
        return true;
    }

    bool ParseVideoFrameHashes(Span<const uint8_t> bytes, VideoFrameHashes& outHashes)
    {
        VideoFrameHashes hashes;
        uint32_t count = 0;
        if (!ReadHeader(bytes, hashes, count) || count > hashes.Frames.max_size())
        {
            return false;
        }

        hashes.Frames.resize(count);
        const uint8_t* record = bytes.data() + HeaderSize;
        for (auto& frame : hashes.Frames)
        {
            frame.Y = ReadLe<uint64_t>(record + FrameRecordOffset::Y);
            frame.U = ReadLe<uint64_t>(record + FrameRecordOffset::U);
            frame.V = ReadLe<uint64_t>(record + FrameRecordOffset::V);
            record += FrameRecordSize;
        }
        outHashes = std::move(hashes);
        return true;
    }

    bool BuildVideoPackage(AnsiStringView entryName, Span<const uint8_t> nvvidBytes, Span<const uint8_t> frameHashBytes,
                           VariableArray<uint8_t>& outBytes, uint64_t& outNvvidHash, AnsiString& outError)
    {
        outError.clear();
        VideoFrameHashes hashes;
        uint32_t count = 0;
        if (nvvidBytes.empty() || !ReadHeader(frameHashBytes, hashes, count))
        {
            outError = "NVVID が空か、フレームハッシュの形式が不正です。";
            return false;
        }

        const PackWriterEntry entries[] = {
            {entryName, Video::EntryType, nvvidBytes, PackCompression::None},
            {entryName, VideoFrameHashFormatV0::EntryType, frameHashBytes, PackCompression::None}
        };
        PackLayout layout;
        if (!BuildPackLayout(entries, Core::Asset::AssetPackageFormatV1::MinimumAlignment, layout, outError))
        {
            return false;
        }
        if (hashes.NvvidHash != layout.PayloadHashes[0])
        {
            outError = "フレームハッシュに記録された NVVID のハッシュが動画と一致しません。";
            return false;
        }
        if (layout.PackageSize > outBytes.max_size())
        {
            outError = "パッケージが出力バッファの上限を超えています。";
            return false;
        }

        VariableArray<uint8_t> bytes(static_cast<size_t>(layout.PackageSize));
        if (!WritePackBytes(entries, layout, bytes, outError))
        {
            return false;
        }
        outBytes = std::move(bytes);
        outNvvidHash = layout.PayloadHashes[0];
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

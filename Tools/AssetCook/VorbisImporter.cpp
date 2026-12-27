#include "VorbisImporter.h"

#include "Audio/AudioDecoder.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstring>
#include <new>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using Modules::Audio::CreateVorbisDecoder;

        static_assert(std::endian::native == std::endian::little);

        constexpr char OpenFailed[] =
            "audio_vorbis_open_failed: Ogg Vorbis を開けません。ページの破損、データの途切れ、複数のストリーム、"
            "末尾の余分なバイト、未対応の設定が考えられます。";
        constexpr char StartOffset[] =
            "audio_vorbis_start_offset: 音声の開始位置が 0 からずれているため、シーク後の再生位置が合いません。";

        bool Fail(AnsiString& error, const char* reason)
        {
            error = reason;
            return false;
        }

        AnsiString Decimal(uint64_t value)
        {
            char digits[21];
            const auto result = std::to_chars(digits, digits + sizeof(digits) - 1, value);
            *result.ptr = '\0';
            return AnsiString(digits);
        }

        // stb は先頭からの復号では位置 0 を、シークではページの granule を基準にする。
        // 途中から切り出した音声で両者がずれないよう、最初の位置を実際の復号数と照合する。
        bool ValidateStartOffset(Span<const uint8_t> bytes, AnsiString& error)
        {
            constexpr size_t fixedHeaderSize = 27;
            constexpr size_t blockSizeOffset = 56;
            constexpr uint8_t eos = 0x04;
            size_t offset = 0;
            while (offset < bytes.size())
            {
                const size_t remaining = bytes.size() - offset;
                const uint8_t* page = bytes.data() + offset;
                if (remaining < fixedHeaderSize)
                {
                    return Fail(error, OpenFailed);
                }
                const size_t headerSize = fixedHeaderSize + page[26];
                if (remaining < headerSize)
                {
                    return Fail(error, OpenFailed);
                }
                size_t pageSize = headerSize;
                for (size_t i = fixedHeaderSize; i < headerSize; ++i)
                {
                    pageSize += page[i];
                }
                if (remaining < pageSize)
                {
                    return Fail(error, OpenFailed);
                }

                int64_t granule;
                std::memcpy(&granule, page + 6, sizeof(granule));
                if (granule == 0 || granule == -1)
                {
                    offset += pageSize;
                    continue;
                }
                if (page[5] & eos)
                {
                    // 最終ページでは末尾の切り詰めと区別できない。
                    return true;
                }
                if (granule < 0)
                {
                    return Fail(error, StartOffset);
                }
                if (bytes.size() <= blockSizeOffset)
                {
                    return Fail(error, OpenFailed);
                }

                // 末尾が切り詰められないよう、写しの終端を 1 ページで出せるフレーム数より先に置く。
                VariableArray<uint8_t> prefix(bytes.data(), page + pageSize);
                uint8_t* lastPage = prefix.data() + offset;
                lastPage[5] |= eos;
                constexpr uint64_t probeGranule = 1ull << 24;
                std::memcpy(lastPage + 6, &probeGranule, sizeof(probeGranule));
                uint32_t crc = 0;
                std::memset(lastPage + 22, 0, sizeof(crc));
                for (size_t i = 0; i < pageSize; ++i)
                {
                    crc ^= static_cast<uint32_t>(lastPage[i]) << 24;
                    for (int bit = 0; bit < 8; ++bit)
                    {
                        crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04c11db7u : 0u);
                    }
                }
                std::memcpy(lastPage + 22, &crc, sizeof(crc));

                auto probe = CreateVorbisDecoder(prefix);
                if (!probe)
                {
                    return Fail(error, OpenFailed);
                }
                // 次ページに続くパケットで失敗しても、直前までの復号数を失わないようにする。
                int16_t frame[2];
                int64_t decoded = 0;
                while (probe->DecodeFrames(frame, 1) != 0)
                {
                    ++decoded;
                }

                // 長いブロックの直後が短いとき、stb は両者の長さの差の 1/4 だけ先まで出力する。
                const uint8_t sizes = bytes[blockSizeOffset];
                const int smallBlock = 1 << (sizes & 0x0f);
                const int largeBlock = 1 << (sizes >> 4);
                const int64_t difference = decoded - granule;
                if (difference != 0 && difference != (largeBlock - smallBlock) / 4)
                {
                    return Fail(error, StartOffset);
                }
                return true;
            }
            return Fail(error, OpenFailed);
        }
    } // namespace

    Span<const uint8_t> DecodedVorbis::GetPcmBytes() const
    {
        return {reinterpret_cast<const uint8_t*>(Samples.data()), Samples.size() * sizeof(int16_t)};
    }

    bool DecodeVorbisPcm16(Span<const uint8_t> oggBytes, DecodedVorbis& outAudio, AnsiString& outError)
    try
    {
        outAudio = {};
        outError.clear();
        if (!oggBytes.data() || oggBytes.size() < 4 || std::memcmp(oggBytes.data(), "OggS", 4) != 0)
        {
            return Fail(outError, "audio_vorbis_not_ogg: 入力の先頭に OggS がありません。");
        }
        auto decoder = CreateVorbisDecoder(oggBytes);
        if (!decoder)
        {
            return Fail(outError, OpenFailed);
        }
        const auto info = decoder->GetInfo();
        if (info.ChannelCount != 1 && info.ChannelCount != 2)
        {
            outError = "audio_vorbis_channels: チャンネル数は " + Decimal(info.ChannelCount) +
                       " です。1 または 2 にしてください。";
            return false;
        }
        if (info.SampleRate != 44100 && info.SampleRate != 48000)
        {
            outError = "audio_vorbis_sample_rate: サンプルレートは " + Decimal(info.SampleRate) +
                       " です。44100 または 48000 にしてください。";
            return false;
        }
        if (!ValidateStartOffset(oggBytes, outError))
        {
            return false;
        }

        DecodedVorbis audio;
        audio.SampleRate = info.SampleRate;
        audio.ChannelCount = info.ChannelCount;
        // 入力が示す総フレーム数は復号するまで信用できない。
        constexpr uint32_t chunkFrames = 65536;
        VariableArray<int16_t> chunk(chunkFrames * info.ChannelCount);
        while (audio.FrameCount < info.TotalFrames)
        {
            const auto requested = static_cast<uint32_t>(std::min<uint64_t>(chunkFrames, info.TotalFrames - audio.FrameCount));
            const uint32_t decoded = decoder->DecodeFrames(chunk.data(), requested);
            audio.FrameCount += decoded;
            if (decoded == 0 || decoder->HasFailed() || audio.FrameCount > info.TotalFrames)
            {
                outError = "audio_vorbis_decode_failed: 全 " + Decimal(info.TotalFrames) + " フレームのうち " +
                           Decimal(audio.FrameCount) + " フレームを復号したところで失敗しました。";
                return false;
            }
            const size_t count = decoded * info.ChannelCount;
            if (count > audio.Samples.max_size() - audio.Samples.size())
            {
                return Fail(outError, "audio_vorbis_decode_failed: PCM16 のサンプル数が配列の上限を超えます。");
            }
            audio.Samples.insert(audio.Samples.end(), chunk.data(), chunk.data() + count);
        }
        outAudio = std::move(audio);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        return Fail(outError, "audio_vorbis_out_of_memory: Ogg Vorbis の復号に必要なメモリを確保できません。");
    }
} // namespace NorvesLib::Tools::AssetCook

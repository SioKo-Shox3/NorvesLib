#include "VorbisImporter.h"

#include "Audio/AudioDecoder.h"
#include "VorbisPageCheck.h"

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
    }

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
            return Fail(outError, VorbisOpenFailed);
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
        if (!ValidateVorbisPagePositions(oggBytes, outError))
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
}

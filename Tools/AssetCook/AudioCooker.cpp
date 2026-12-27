#include "AudioCooker.h"

#include "AudioImporter.h"
#include "AudioProcessing.h"
#include "VorbisImporter.h"
#include "Asset/AssetBlob.h"
#include "Asset/AssetManifest.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/CookedAudioFormat.h"
#include "Container/Span.h"
#include "Resource/AudioImportSettings.h"

#include <bit>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        uint16_t ReadLe16(const uint8_t* data, size_t offset)
        {
            return static_cast<uint16_t>(data[offset]) |
                   static_cast<uint16_t>(static_cast<uint16_t>(data[offset + 1]) << 8);
        }

        uint32_t ReadLe32(const uint8_t* data, size_t offset)
        {
            return static_cast<uint32_t>(data[offset]) |
                   (static_cast<uint32_t>(data[offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[offset + 2]) << 16) |
                   (static_cast<uint32_t>(data[offset + 3]) << 24);
        }

        void WriteLe16(Core::Container::VariableArray<uint8_t>& bytes, size_t offset, uint16_t value)
        {
            bytes[offset] = static_cast<uint8_t>(value & 0xffu);
            bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
        }

        void WriteLe32(Core::Container::VariableArray<uint8_t>& bytes, size_t offset, uint32_t value)
        {
            bytes[offset] = static_cast<uint8_t>(value & 0xffu);
            bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
            bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xffu);
            bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xffu);
        }

        void WriteLe64(Core::Container::VariableArray<uint8_t>& bytes, size_t offset, uint64_t value)
        {
            WriteLe32(bytes, offset, static_cast<uint32_t>(value));
            WriteLe32(bytes, offset + 4, static_cast<uint32_t>(value >> 32));
        }

        bool HasFourCc(const uint8_t* data, const char (&text)[5])
        {
            return std::memcmp(data, text, 4) == 0;
        }

        AudioMeasurement MeasureCookedAudio(const Core::Asset::CookedAudioData& audio)
        {
            return MeasurePcm16(audio.GetPcmBytes(), audio.ChannelCount, audio.SampleRate,
                                audio.HasLoop, audio.LoopStartFrame, audio.LoopEndFrame);
        }

        bool WriteNvaudV1(Core::Container::Span<const uint8_t> source, Core::Container::Span<const uint8_t> payload,
                          const Core::AssetImport::AudioImportSettings& settings,
                          AudioCookResult& result, Core::Container::AnsiString& outError)
        {
            using namespace Core::Asset::CookedAudioFormatV1;
            Core::Container::VariableArray<uint8_t> bytes;
            if (payload.size() > bytes.max_size() - HeaderSize)
            {
                outError = "audio_size_overflow: NVAUD v1 のファイルサイズが配列の上限を超えます。";
                return false;
            }

            const bool bPcm16 = result.Codec == Core::Asset::CookedAudioCodec::Pcm16;
            const uint16_t bitsPerSample = bPcm16 ? 16 : 0;
            const uint16_t blockAlignment = bPcm16 ? static_cast<uint16_t>(result.ChannelCount * sizeof(int16_t)) : 0;
            const auto category = static_cast<Core::Asset::CookedAudioCategory>(settings.Category);
            const float gainDb = static_cast<float>(settings.GainDb);
            // 設定のハッシュでは正負のゼロを区別しないため、出力も正のゼロにそろえる。
            const auto gainBits = std::bit_cast<uint32_t>(gainDb == 0.0f ? 0.0f : gainDb);
            const auto payloadHash = Core::Asset::ComputeCookedAudioPayloadHash(payload.data(), payload.size());
            bytes.assign(HeaderSize + payload.size(), 0);
            std::memcpy(bytes.data() + HeaderOffset::Magic, Magic, MagicSize);
            WriteLe32(bytes, HeaderOffset::HeaderSize, static_cast<uint32_t>(HeaderSize));
            WriteLe16(bytes, HeaderOffset::VersionMajor, VersionMajor);
            WriteLe16(bytes, HeaderOffset::VersionMinor, VersionMinor);
            WriteLe32(bytes, HeaderOffset::EndianMarker, EndianMarker);
            WriteLe16(bytes, HeaderOffset::Codec, static_cast<uint16_t>(result.Codec));
            WriteLe64(bytes, HeaderOffset::FileSize, bytes.size());
            WriteLe64(bytes, HeaderOffset::PayloadOffset, HeaderSize);
            WriteLe64(bytes, HeaderOffset::PayloadSize, payload.size());
            WriteLe64(bytes, HeaderOffset::PayloadHash, payloadHash);
            WriteLe64(bytes, HeaderOffset::TotalFrames, result.FrameCount);
            if (result.bHasLoop)
            {
                WriteLe16(bytes, HeaderOffset::Flags, FlagHasLoop);
                WriteLe64(bytes, HeaderOffset::LoopStartFrame, result.LoopStartFrame);
                WriteLe64(bytes, HeaderOffset::LoopEndFrame, result.LoopEndFrame);
            }
            WriteLe32(bytes, HeaderOffset::SampleRate, result.SampleRate);
            WriteLe16(bytes, HeaderOffset::ChannelCount, result.ChannelCount);
            WriteLe16(bytes, HeaderOffset::BitsPerSample, bitsPerSample);
            WriteLe16(bytes, HeaderOffset::BlockAlignment, blockAlignment);
            WriteLe16(bytes, HeaderOffset::Category, static_cast<uint16_t>(category));
            // stb_vorbis は先頭の余分なフレームを出さず、開始位置が 0 でない入力は DecodeVorbisPcm16 が拒否する。
            WriteLe32(bytes, HeaderOffset::EncoderDelay, 0);
            WriteLe32(bytes, HeaderOffset::GainDb, gainBits);
            std::memcpy(bytes.data() + HeaderSize, payload.data(), payload.size());

            const auto parsed = Core::Asset::ParseCookedAudioV1(Core::Asset::AssetBlob::CopyBytes(
                Core::Container::Span<const uint8_t>(bytes.data(), bytes.size())));
            const auto& decoded = parsed.Audio;
            if (!parsed.Succeeded() || decoded.FormatVersion != VersionMajor || decoded.Codec != result.Codec ||
                decoded.PayloadOffset != HeaderSize || decoded.PayloadSize != payload.size() || decoded.PayloadHash != payloadHash ||
                decoded.TotalFrames != result.FrameCount || decoded.SampleRate != result.SampleRate ||
                decoded.ChannelCount != result.ChannelCount || decoded.BitsPerSample != bitsPerSample ||
                decoded.BlockAlignment != blockAlignment || decoded.EncoderDelay != 0 ||
                decoded.HasLoop != result.bHasLoop || decoded.LoopStartFrame != result.LoopStartFrame ||
                decoded.LoopEndFrame != result.LoopEndFrame || decoded.Category != category ||
                std::bit_cast<uint32_t>(decoded.GainDb) != gainBits)
            {
                outError = "audio_self_validation_failed: 書き出した NVAUD v1 の検証に失敗しました。";
                return false;
            }

            result.EntryType = EntryType;
            result.EntryTypeText = Core::Asset::FormatAssetPackageFourCCText(EntryType);
            result.CookedVersion = VersionMajor;
            result.SourceHash = Core::AssetImport::AppendAudioImportSettingsHash(
                Core::Asset::ComputeAssetPackagePayloadHash(source.data(), source.size()), settings);
            result.GainDb = decoded.GainDb;
            result.Category = decoded.Category;
            result.BlockAlignment = blockAlignment;
            result.NvaudBytes.swap(bytes);
            return true;
        }

        bool CookWaveToNvaudV1(const uint8_t* sourceData, size_t sourceSize,
                               const Core::AssetImport::AudioImportSettings& settings,
                               AudioCookResult& outResult, Core::Container::AnsiString& outError)
        try
        {
            ImportedAudio audio;
            AudioProcessingReport processing;
            Core::Container::VariableArray<uint8_t> pcm;
            if (!ImportWave(sourceData, sourceSize, audio, outError) ||
                !ApplyAudioLoopSettings(audio, settings, outError) ||
                !ResampleImportedAudio(audio, outError) ||
                !ProcessImportedAudio(audio, settings, processing, outError) ||
                !FinalizeAudioLoop(audio, settings, outError) ||
                !QuantizeImportedAudioToPcm16(audio, pcm, outError))
            {
                return false;
            }

            AudioCookResult result;
            result.SampleRate = audio.SampleRate;
            result.ChannelCount = static_cast<uint16_t>(audio.Channels.size());
            result.FrameCount = audio.FrameCount;
            result.bHasLoop = audio.bHasLoop;
            result.LoopStartFrame = audio.LoopStartFrame;
            result.LoopEndFrame = audio.LoopEndFrame;
            audio.Channels.clear();
            if (!WriteNvaudV1({sourceData, sourceSize}, pcm, settings, result, outError))
            {
                return false;
            }

            result.Measurement = MeasurePcm16(pcm, result.ChannelCount, result.SampleRate,
                                              result.bHasLoop, result.LoopStartFrame, result.LoopEndFrame);
            result.ClippedSamples = audio.ClippedSamples;
            result.TrimmedFrames = processing.TrimmedFrames;
            result.bNormalized = processing.bNormalized;
            result.NormalizeGainDb = processing.NormalizeGainDb;
            result.Warnings.swap(audio.Warnings);
            outResult = std::move(result);
            return true;
        }
        catch (const std::bad_alloc&)
        {
            outResult = {};
            outError = "NVAUD v1 の作成に必要なメモリを確保できません。";
            return false;
        }
    } // namespace

    bool IsSupportedAudioCookFormat(Core::Container::AnsiStringView format)
    {
        using namespace Core::Asset::CookedAudioFormatV1;
        using Core::Container::AnsiStringView;
        return format == AnsiStringView("nvaud.v0.pcm16") || format == AnsiStringView(ManifestFormatPcm16) ||
               format == AnsiStringView(ManifestFormatVorbis);
    }

    bool CookOggToNvaudV1(const uint8_t* sourceData, size_t sourceSize,
                          const Core::AssetImport::AudioImportSettings& settings,
                          AudioCookResult& outResult, Core::Container::AnsiString& outError)
    try
    {
        outResult = {};
        outError.clear();
        if (settings.Has(Core::AssetImport::AudioKeyTrim) || settings.Has(Core::AssetImport::AudioKeyNormalize) ||
            settings.bMonoDownmix)
        {
            outError = "audio_vorbis_waveform_settings: Vorbis は圧縮したまま取り込むため、波形を変更できません。"
                       "trim と normalize は指定せず、mono_downmix は false にしてください。";
            return false;
        }

        const Core::Container::Span<const uint8_t> ogg(sourceData, sourceSize);
        DecodedVorbis audio;
        VorbisLoop loop;
        if (!DecodeVorbisPcm16(ogg, audio, outError) ||
            !ResolveVorbisLoop(ogg, audio.FrameCount, settings, loop, outError))
        {
            return false;
        }

        AudioCookResult result;
        result.Codec = Core::Asset::CookedAudioCodec::Vorbis;
        result.SampleRate = audio.SampleRate;
        result.ChannelCount = audio.ChannelCount;
        result.FrameCount = audio.FrameCount;
        result.bHasLoop = loop.bHasLoop;
        result.LoopStartFrame = loop.StartFrame;
        result.LoopEndFrame = loop.EndFrame;
        if (!WriteNvaudV1(ogg, ogg, settings, result, outError))
        {
            return false;
        }

        result.Measurement = MeasurePcm16(audio.GetPcmBytes(), audio.ChannelCount, audio.SampleRate,
                                          loop.bHasLoop, loop.StartFrame, loop.EndFrame);
        outResult = std::move(result);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        outResult = {};
        outError = "audio_vorbis_out_of_memory: NVAUD v1 の作成に必要なメモリを確保できません。";
        return false;
    }

    bool CookWaveToNvaud(const uint8_t* sourceData,
                         size_t sourceSize,
                         Core::Container::AnsiStringView format,
                         const Core::AssetImport::AudioImportSettings& settings,
                         AudioCookResult& outResult,
                         Core::Container::AnsiString& outError)
    {
        outResult = {};
        outError.clear();
        if (format == Core::Container::AnsiStringView(Core::Asset::CookedAudioFormatV1::ManifestFormatPcm16))
        {
            return CookWaveToNvaudV1(sourceData, sourceSize, settings, outResult, outError);
        }
        if (format != Core::Container::AnsiStringView("nvaud.v0.pcm16"))
        {
            outError = "unsupported audio cook format";
            return false;
        }
        if (settings.IsPresent())
        {
            outError = "audio_settings_require_v1: audio 節に設定を指定するには nvaud.v1.pcm16 を使用してください。";
            return false;
        }
        if (sourceData == nullptr || sourceSize < 12 ||
            !HasFourCc(sourceData, "RIFF") || !HasFourCc(sourceData + 8, "WAVE"))
        {
            outError = "input is not a RIFF WAVE file";
            return false;
        }
        if (ReadLe32(sourceData, 4) != sourceSize - 8)
        {
            outError = "RIFF size does not match input size";
            return false;
        }

        bool bFoundFormat = false;
        bool bFoundData = false;
        uint16_t audioFormat = 0;
        uint16_t channelCount = 0;
        uint32_t sampleRate = 0;
        uint32_t byteRate = 0;
        uint16_t blockAlignment = 0;
        uint16_t bitsPerSample = 0;
        const uint8_t* pcmData = nullptr;
        size_t pcmSize = 0;
        size_t cursor = 12;
        while (cursor < sourceSize)
        {
            if (sourceSize - cursor < 8)
            {
                outError = "truncated WAVE chunk header";
                return false;
            }
            const uint32_t chunkSize = ReadLe32(sourceData, cursor + 4);
            const size_t chunkDataOffset = cursor + 8;
            if (chunkDataOffset > sourceSize || chunkSize > sourceSize - chunkDataOffset)
            {
                outError = "WAVE chunk exceeds input size";
                return false;
            }

            if (HasFourCc(sourceData + cursor, "fmt "))
            {
                if (bFoundFormat || chunkSize != 16)
                {
                    outError = "WAVE must contain one canonical 16-byte fmt chunk";
                    return false;
                }
                audioFormat = ReadLe16(sourceData, chunkDataOffset);
                channelCount = ReadLe16(sourceData, chunkDataOffset + 2);
                sampleRate = ReadLe32(sourceData, chunkDataOffset + 4);
                byteRate = ReadLe32(sourceData, chunkDataOffset + 8);
                blockAlignment = ReadLe16(sourceData, chunkDataOffset + 12);
                bitsPerSample = ReadLe16(sourceData, chunkDataOffset + 14);
                bFoundFormat = true;
            }
            else if (HasFourCc(sourceData + cursor, "data"))
            {
                if (bFoundData)
                {
                    outError = "WAVE must contain one data chunk";
                    return false;
                }
                pcmData = sourceData + chunkDataOffset;
                pcmSize = chunkSize;
                bFoundData = true;
            }

            const size_t paddedChunkSize = static_cast<size_t>(chunkSize) + (chunkSize & 1u);
            if (paddedChunkSize > sourceSize - chunkDataOffset)
            {
                outError = "WAVE chunk padding exceeds input size";
                return false;
            }
            cursor = chunkDataOffset + paddedChunkSize;
        }

        if (!bFoundFormat || !bFoundData)
        {
            outError = "WAVE requires fmt and data chunks";
            return false;
        }
        if (audioFormat != 1 || bitsPerSample != 16)
        {
            outError = "audio v0 requires signed PCM16";
            return false;
        }
        if (channelCount != 1 && channelCount != 2)
        {
            outError = "audio v0 requires mono or stereo";
            return false;
        }
        if (sampleRate != 44100 && sampleRate != 48000)
        {
            outError = "audio v0 requires 44.1 or 48 kHz";
            return false;
        }
        const uint16_t expectedBlockAlignment = static_cast<uint16_t>(channelCount * sizeof(int16_t));
        if (blockAlignment != expectedBlockAlignment || byteRate != sampleRate * blockAlignment)
        {
            outError = "WAVE block alignment or byte rate is inconsistent";
            return false;
        }
        if (pcmSize == 0 || pcmSize % blockAlignment != 0)
        {
            outError = "WAVE PCM payload is not strictly block aligned";
            return false;
        }
        if (pcmSize > std::numeric_limits<size_t>::max() - Core::Asset::CookedAudioFormatV0::HeaderSize)
        {
            outError = "audio payload size overflow";
            return false;
        }

        using namespace Core::Asset::CookedAudioFormatV0;
        outResult.NvaudBytes.assign(HeaderSize + pcmSize, 0);
        std::memcpy(outResult.NvaudBytes.data() + HeaderOffset::Magic, Magic, MagicSize);
        WriteLe32(outResult.NvaudBytes, HeaderOffset::HeaderSize, static_cast<uint32_t>(HeaderSize));
        WriteLe16(outResult.NvaudBytes, HeaderOffset::VersionMajor, VersionMajor);
        WriteLe16(outResult.NvaudBytes, HeaderOffset::VersionMinor, VersionMinor);
        WriteLe32(outResult.NvaudBytes, HeaderOffset::EndianMarker, EndianMarker);
        WriteLe64(outResult.NvaudBytes, HeaderOffset::FileSize, outResult.NvaudBytes.size());
        WriteLe64(outResult.NvaudBytes, HeaderOffset::PayloadOffset, HeaderSize);
        WriteLe64(outResult.NvaudBytes, HeaderOffset::PayloadSize, pcmSize);
        WriteLe64(outResult.NvaudBytes,
                  HeaderOffset::PayloadHash,
                  Core::Asset::ComputeCookedAudioPayloadHash(pcmData, pcmSize));
        WriteLe32(outResult.NvaudBytes, HeaderOffset::SampleRate, sampleRate);
        WriteLe16(outResult.NvaudBytes, HeaderOffset::ChannelCount, channelCount);
        WriteLe16(outResult.NvaudBytes, HeaderOffset::BitsPerSample, bitsPerSample);
        WriteLe16(outResult.NvaudBytes, HeaderOffset::BlockAlignment, blockAlignment);
        std::memcpy(outResult.NvaudBytes.data() + HeaderSize, pcmData, pcmSize);

        const auto parsed = Core::Asset::ParseCookedAudio(Core::Asset::AssetBlob::CopyBytes(
            Core::Container::Span<const uint8_t>(outResult.NvaudBytes.data(), outResult.NvaudBytes.size())));
        if (!parsed.Succeeded())
        {
            outResult = {};
            outError = "cooked audio self-validation failed";
            return false;
        }

        outResult.SourceHash = Core::Asset::ComputeAssetPackagePayloadHash(sourceData, sourceSize);
        outResult.Measurement = MeasureCookedAudio(parsed.Audio);
        outResult.SampleRate = sampleRate;
        outResult.ChannelCount = channelCount;
        outResult.BlockAlignment = blockAlignment;
        outResult.FrameCount = pcmSize / blockAlignment;
        outResult.EntryType = EntryType;
        outResult.EntryTypeText = Core::Asset::FormatAssetPackageFourCCText(EntryType);
        outResult.CookedVersion = VersionMajor;
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook

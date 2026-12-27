#include "AudioImporter.h"

#include "Random/RandomStream.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <numeric>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::VariableArray;

        constexpr uint32_t TargetRate = 48000;
        constexpr uint64_t DitherSeed = 0x4E56415544ULL;
        constexpr uint64_t DitherStreamId = 1;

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

        bool HasFourCc(const uint8_t* data, const char (&text)[5])
        {
            return std::memcmp(data, text, 4) == 0;
        }

        uint16_t ReadLe16(const uint8_t* data)
        {
            return static_cast<uint16_t>(data[0] | (data[1] << 8));
        }

        uint32_t ReadLe32(const uint8_t* data)
        {
            return ReadLe16(data) | (static_cast<uint32_t>(ReadLe16(data + 2)) << 16);
        }

        struct WaveChunk
        {
            const uint8_t* Data = nullptr;
            uint32_t Size = 0;
        };

        struct WaveChunks
        {
            WaveChunk Format;
            WaveChunk Samples;
            WaveChunk Sampler;
        };

        bool ReadChunks(const uint8_t* source, size_t size, WaveChunks& chunks,
                        VariableArray<AnsiString>& warnings, AnsiString& error)
        {
            if (!source || size < 12 || !HasFourCc(source, "RIFF") || !HasFourCc(source + 8, "WAVE"))
            {
                return Fail(error, "入力に RIFF WAVE ヘッダがありません。");
            }
            const bool bRiffSizeMismatch = ReadLe32(source + 4) != size - 8;
            if (bRiffSizeMismatch)
            {
                warnings.emplace_back("RIFF のサイズが入力の長さと一致しません。");
            }
            size_t cursor = 12;
            while (cursor < size)
            {
                if (size - cursor < 8)
                {
                    if (bRiffSizeMismatch && chunks.Format.Data && chunks.Samples.Data)
                    {
                        warnings.emplace_back("入力の末尾にチャンクヘッダに満たないデータがあるため、読み飛ばしました。");
                        break;
                    }
                    return Fail(error, "WAVE のチャンクヘッダが途中で切れています。");
                }
                const uint8_t* header = source + cursor;
                cursor += 8;
                const WaveChunk chunk{source + cursor, ReadLe32(header + 4)};
                if (chunk.Size > size - cursor)
                {
                    return Fail(error, "WAVE のチャンクが入力の末尾を超えています。");
                }

                if (HasFourCc(header, "fmt "))
                {
                    if (chunks.Format.Data)
                    {
                        return Fail(error, "fmt チャンクが重複しています。");
                    }
                    chunks.Format = chunk;
                }
                else if (HasFourCc(header, "data"))
                {
                    if (chunks.Samples.Data)
                    {
                        return Fail(error, "data チャンクが重複しています。");
                    }
                    chunks.Samples = chunk;
                }
                else if (HasFourCc(header, "smpl"))
                {
                    if (chunks.Sampler.Data)
                    {
                        warnings.emplace_back("2 つ目以降の smpl チャンクを読み飛ばしました。");
                    }
                    else
                    {
                        chunks.Sampler = chunk;
                    }
                }

                cursor += chunk.Size;
                if (chunk.Size & 1u)
                {
                    if (cursor == size)
                    {
                        warnings.emplace_back("最後のチャンクに詰め物の 1 バイトがありません。");
                        break;
                    }
                    ++cursor;
                }
            }
            if (!chunks.Format.Data || !chunks.Samples.Data)
            {
                return Fail(error, "WAVE には fmt と data の両チャンクが必要です。");
            }
            return true;
        }

        struct WaveFormat
        {
            uint16_t ChannelCount = 0;
            uint16_t BlockAlignment = 0;
            uint16_t Bits = 0;
            bool bFloat = false;
        };

        bool ReadFormat(WaveChunk chunk, WaveFormat& format, ImportedAudio& audio, AnsiString& error)
        {
            if (chunk.Size < 16)
            {
                return Fail(error, "fmt チャンクが 16 バイトに満たないため、音声形式を読み取れません。");
            }
            const uint8_t* data = chunk.Data;
            uint16_t tag = ReadLe16(data);
            format.ChannelCount = ReadLe16(data + 2);
            audio.SampleRate = ReadLe32(data + 4);
            format.BlockAlignment = ReadLe16(data + 12);
            format.Bits = ReadLe16(data + 14);
            if (tag == 0xFFFE)
            {
                if (chunk.Size < 40 || ReadLe16(data + 16) < 22 || 18u + ReadLe16(data + 16) > chunk.Size)
                {
                    return Fail(error, "WAVE_FORMAT_EXTENSIBLE の拡張部の長さが不正です。");
                }
                if (ReadLe16(data + 18) > format.Bits)
                {
                    return Fail(error, "有効ビット数がサンプルのビット数を超えています。");
                }
                constexpr uint8_t GuidTail[] = {
                    0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
                tag = data[24];
                if ((tag != 1 && tag != 3) || std::memcmp(data + 25, GuidTail, sizeof(GuidTail)) != 0)
                {
                    return Fail(error, "WAVE_FORMAT_EXTENSIBLE の SubFormat が PCM または浮動小数点の GUID と一致しません。");
                }
            }

            switch (tag)
            {
            case 1:
                if (format.Bits == 8)
                {
                    return Fail(error, "8 ビット PCM には対応していません。");
                }
                if (format.Bits != 16 && format.Bits != 24 && format.Bits != 32)
                {
                    return Fail(error, "PCM のビット数は 16、24、32 のいずれかにしてください。");
                }
                audio.bPcm16Exact = format.Bits == 16;
                break;
            case 3:
                if (format.Bits != 32 && format.Bits != 64)
                {
                    return Fail(error, "浮動小数点のビット数は 32 または 64 にしてください。");
                }
                format.bFloat = true;
                break;
            case 2:
                return Fail(error, "Microsoft ADPCM には対応していません。");
            case 0x11:
                return Fail(error, "IMA ADPCM には対応していません。");
            case 6:
                return Fail(error, "A-law には対応していません。");
            case 7:
                return Fail(error, "μ-law には対応していません。");
            default:
                error = "未対応の WAVE 形式です。形式タグは " + Decimal(tag) + " です。";
                return false;
            }
            if (format.ChannelCount != 1 && format.ChannelCount != 2)
            {
                return Fail(error, "チャンネル数は 1 または 2 にしてください。");
            }
            if (audio.SampleRate == 0)
            {
                return Fail(error, "サンプルレートに 0 Hz は指定できません。");
            }
            if (format.BlockAlignment != format.ChannelCount * format.Bits / 8)
            {
                return Fail(error, "ブロックの大きさがチャンネル数とビット数に合いません。");
            }
            if (ReadLe32(data + 8) != static_cast<uint64_t>(audio.SampleRate) * format.BlockAlignment)
            {
                audio.Warnings.emplace_back("1 秒あたりのバイト数がサンプルレートとブロックの大きさに合いません。");
            }
            return true;
        }

        bool ReadLoop(WaveChunk chunk, ImportedAudio& audio, AnsiString& error)
        {
            if (!chunk.Data)
            {
                return true;
            }
            if (chunk.Size < 32)
            {
                return Fail(error, "smpl チャンクからループの数を読み取れません。");
            }
            const uint32_t count = ReadLe32(chunk.Data + 28);
            if (count == 0)
            {
                return true;
            }
            if (chunk.Size < 36 + 24)
            {
                return Fail(error, "smpl チャンクの最初のループ情報が途中で切れています。");
            }
            if (count > 1)
            {
                audio.Warnings.emplace_back("smpl に複数のループがあるため、最初の 1 件だけを読み取ります。");
            }

            const uint8_t* loop = chunk.Data + 36;
            if (ReadLe32(loop + 4) != 0)
            {
                audio.Warnings.emplace_back("前向き以外のループには対応していないため、ループを無効にしました。");
                return true;
            }
            const uint64_t start = ReadLe32(loop + 8);
            const uint64_t end = ReadLe32(loop + 12);
            if (start > end || start >= audio.FrameCount || end > audio.FrameCount)
            {
                return Fail(error, "smpl のループ範囲が不正です。開始位置と終了位置を確認してください。");
            }
            if (ReadLe32(loop + 20) != 0)
            {
                audio.Warnings.emplace_back("smpl の繰り返し回数を無視し、無限に繰り返します。");
            }
            audio.bHasLoop = true;
            audio.LoopStartFrame = start;
            audio.LoopEndFrame = end + 1;
            if (end == audio.FrameCount)
            {
                audio.LoopEndFrame = audio.FrameCount;
                audio.Warnings.emplace_back("smpl の終了位置がフレーム数と同じため、最後のフレームまでをループします。");
            }
            return true;
        }

        float ReadSample(const uint8_t* data, const WaveFormat& format)
        {
            if (format.bFloat)
            {
                if (format.Bits == 32)
                {
                    return std::bit_cast<float>(ReadLe32(data));
                }
                const uint64_t bits = ReadLe32(data) | (static_cast<uint64_t>(ReadLe32(data + 4)) << 32);
                return static_cast<float>(std::bit_cast<double>(bits));
            }
            if (format.Bits == 16)
            {
                return static_cast<int16_t>(ReadLe16(data)) / 32768.0f;
            }
            if (format.Bits == 24)
            {
                const uint32_t bits = ReadLe16(data) | (static_cast<uint32_t>(data[2]) << 16);
                const int32_t sample = static_cast<int32_t>(bits ^ 0x800000u) - 0x800000;
                return static_cast<float>(sample) / 8388608.0f;
            }
            return static_cast<float>(static_cast<int32_t>(ReadLe32(data)) / 2147483648.0);
        }

        bool DecodeSamples(WaveChunk samples, const WaveFormat& format, ImportedAudio& audio, AnsiString& error)
        {
            audio.Channels.resize(format.ChannelCount);
            if (audio.FrameCount > audio.Channels.front().max_size())
            {
                return Fail(error, "WAVE のフレーム数が配列に収まる上限を超えています。");
            }
            const size_t frames = static_cast<size_t>(audio.FrameCount);
            for (size_t channel = 0; channel < format.ChannelCount; ++channel)
            {
                audio.Channels[channel].resize(frames);
                float* output = audio.Channels[channel].data();
                const size_t offset = channel * (format.Bits / 8);
                for (size_t frame = 0; frame < frames; ++frame)
                {
                    const float value = ReadSample(samples.Data + frame * format.BlockAlignment + offset, format);
                    if (!std::isfinite(value))
                    {
                        return Fail(error, "サンプルを単精度で読み取った結果、NaN または無限大になりました。");
                    }
                    output[frame] = value;
                }
            }
            return true;
        }

        bool ValidateChannels(const ImportedAudio& audio, AnsiString& error)
        {
            if (audio.FrameCount == 0 || audio.Channels.empty() || audio.Channels.size() > 2)
            {
                return Fail(error, "1 または 2 チャンネルで、1 フレーム以上の音声が必要です。");
            }
            for (const auto& channel : audio.Channels)
            {
                if (channel.size() != audio.FrameCount)
                {
                    return Fail(error, "チャンネルのサンプル数がフレーム数と一致しません。");
                }
            }
            return true;
        }

        double BesselI0(double x)
        {
            const double factor = x * x / 4.0;
            double term = 1.0;
            double sum = 1.0;
            for (int i = 1; term > sum * std::numeric_limits<double>::epsilon(); ++i)
            {
                term *= factor / (i * i);
                sum += term;
            }
            return sum;
        }

        struct ResampleFilter
        {
            uint64_t L;
            uint64_t M;
            int HalfWidth = 0;
            uint64_t Rows = 0;
            VariableArray<float> Coefficients;
        };

        bool BuildFilter(ResampleFilter& filter, uint32_t sampleRate, uint64_t outputFrames, AnsiString& error)
        {
            constexpr double Pi = 3.14159265358979323846;
            constexpr double Beta = 10.06;
            const double scale = std::max(1.0, static_cast<double>(sampleRate) / TargetRate);
            const double width = 64.0 * scale;
            const double cutoff = 0.475 / scale;
            const double denominator = BesselI0(Beta);
            const int half = static_cast<int>(std::ceil(width));
            const uint64_t taps = 2ull * half;
            filter.HalfWidth = half;
            filter.Rows = std::min(filter.L, outputFrames);
            if (filter.Rows > filter.Coefficients.max_size() / taps)
            {
                return Fail(error, "フィルターの係数の総数が配列に収まる上限を超えます。");
            }
            filter.Coefficients.resize(static_cast<size_t>(filter.Rows * taps));
            // 1 行の係数の数は入力レートで決まる。正規化が済むまで 1 行分だけ倍精度で持つ。
            VariableArray<double> weights(static_cast<size_t>(taps));
            double* row = weights.data();
            float* destination = filter.Coefficients.data();
            // L と M は互いに素なので、出力順に L 行作れば全位相が一度ずつ現れる。
            for (uint64_t i = 0; i < filter.Rows; ++i)
            {
                const uint64_t phase = i * filter.M % filter.L;
                const double fraction = static_cast<double>(phase) / static_cast<double>(filter.L);
                double sum = 0.0;
                for (int k = 1 - half; k <= half; ++k)
                {
                    const double t = k - fraction;
                    double weight = 0.0;
                    if (std::abs(t) <= width)
                    {
                        const double angle = Pi * (2.0 * cutoff * t);
                        const double sinc = angle == 0.0 ? 1.0 : std::sin(angle) / angle;
                        const double u = t / width;
                        const double window = BesselI0(Beta * std::sqrt(1.0 - u * u)) / denominator;
                        weight = 2.0 * cutoff * sinc * window;
                    }
                    row[k + half - 1] = weight;
                    sum += weight;
                }
                for (uint64_t j = 0; j < taps; ++j)
                {
                    *destination++ = static_cast<float>(row[j] / sum);
                }
            }
            return true;
        }

        double FilterSample(const float* input, int64_t frames, int64_t first, const float* weights,
                            int taps, int64_t loopStart, int64_t loopEnd)
        {
            double sum = 0.0;
            if (first >= 0 && first + taps <= (loopEnd ? loopEnd : frames))
            {
                const float* samples = input + first;
                for (int i = 0; i < taps; ++i)
                {
                    sum += static_cast<double>(samples[i]) * weights[i];
                }
                return sum;
            }

            for (int i = 0; i < taps; ++i)
            {
                int64_t index = first + i;
                if (loopEnd && index >= loopEnd)
                {
                    index = loopStart + (index - loopEnd) % (loopEnd - loopStart);
                }
                else if (loopEnd && loopStart == 0 && index < 0)
                {
                    // -1 は末尾、-loopEnd は先頭に対応する。
                    index = loopEnd - 1 - (-1 - index) % loopEnd;
                }
                if (index >= 0 && index < frames)
                {
                    sum += static_cast<double>(input[index]) * weights[i];
                }
            }
            return sum;
        }

        bool ResampleChannels(ImportedAudio& audio, AnsiString& error)
        {
            if (!ValidateChannels(audio, error))
            {
                return false;
            }
            if (audio.SampleRate == 0)
            {
                return Fail(error, "変換元のサンプルレートが 0 Hz のため、変換できません。");
            }
            const uint32_t divisor = std::gcd(audio.SampleRate, TargetRate);
            ResampleFilter filter{};
            filter.L = TargetRate / divisor;
            filter.M = audio.SampleRate / divisor;
            const uint64_t l = filter.L;
            const uint64_t m = filter.M;
            // 切り上げに必要な加算も含めて確認する。出力の各 n について n × M < 入力フレーム数 × L。
            if (audio.FrameCount > (std::numeric_limits<uint64_t>::max() - (m - 1)) / l)
            {
                return Fail(error, "サンプルレート変換のフレーム位置が整数の上限を超えます。");
            }
            const uint64_t outputFrames = (audio.FrameCount * l + (m - 1)) / m;
            if (outputFrames > audio.Channels.front().max_size())
            {
                return Fail(error, "変換後のフレーム数が配列に収まる上限を超えます。");
            }
            uint64_t outputStart = 0;
            uint64_t outputEnd = 0;
            if (audio.bHasLoop)
            {
                if (audio.LoopStartFrame >= audio.LoopEndFrame || audio.LoopEndFrame > audio.FrameCount)
                {
                    return Fail(error, "変換元のループ範囲が不正です。");
                }
                outputStart = std::min((audio.LoopStartFrame * l + m / 2) / m, outputFrames);
                outputEnd = std::min((audio.LoopEndFrame * l + m / 2) / m, outputFrames);
                if (outputStart >= outputEnd)
                {
                    return Fail(error, "48 kHz に変換するとループの開始位置と終了位置が重なります。");
                }
            }

            if (!BuildFilter(filter, audio.SampleRate, outputFrames, error))
            {
                return false;
            }
            const int taps = 2 * filter.HalfWidth;
            const float* table = filter.Coefficients.data();
            const int64_t frames = static_cast<int64_t>(audio.FrameCount);
            const int64_t start = audio.bHasLoop ? static_cast<int64_t>(audio.LoopStartFrame) : 0;
            const int64_t end = audio.bHasLoop ? static_cast<int64_t>(audio.LoopEndFrame) : 0;
            for (auto& channel : audio.Channels)
            {
                VariableArray<float> converted(static_cast<size_t>(outputFrames));
                const float* input = channel.data();
                float* output = converted.data();
                for (uint64_t n = 0; n < outputFrames; ++n)
                {
                    const int64_t base = static_cast<int64_t>(n * m / l);
                    const float* weights = table + (n % filter.Rows) * taps;
                    // ループ終了後の音声には、巻き戻しを適用しない。
                    const double sample = FilterSample(input, frames, base + 1 - filter.HalfWidth,
                                                       weights, taps, start, n < outputEnd ? end : 0);
                    output[n] = static_cast<float>(sample);
                    if (!std::isfinite(output[n]))
                    {
                        return Fail(error, "サンプルレート変換後の値が単精度の範囲を超えました。");
                    }
                }
                channel.swap(converted);
            }
            audio.FrameCount = outputFrames;
            audio.SampleRate = TargetRate;
            audio.bPcm16Exact = false;
            audio.LoopStartFrame = outputStart;
            audio.LoopEndFrame = outputEnd;
            return true;
        }
    } // namespace

    bool ImportWave(const uint8_t* sourceData, size_t sourceSize, ImportedAudio& outAudio, AnsiString& outError)
    try
    {
        outAudio = {};
        outError.clear();
        ImportedAudio audio;
        WaveChunks chunks;
        WaveFormat format;
        if (!ReadChunks(sourceData, sourceSize, chunks, audio.Warnings, outError) ||
            !ReadFormat(chunks.Format, format, audio, outError))
        {
            return false;
        }
        if (chunks.Samples.Size == 0 || chunks.Samples.Size % format.BlockAlignment != 0)
        {
            return Fail(outError, "data チャンクが空か、最後のフレームが途中で切れています。");
        }
        audio.FrameCount = chunks.Samples.Size / format.BlockAlignment;
        if (!ReadLoop(chunks.Sampler, audio, outError) || !DecodeSamples(chunks.Samples, format, audio, outError))
        {
            return false;
        }
        outAudio = std::move(audio);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        return Fail(outError, "WAVE の読み取りに必要なメモリを確保できません。");
    }

    bool ResampleImportedAudio(ImportedAudio& audio, AnsiString& outError)
    try
    {
        outError.clear();
        if (audio.SampleRate == 44100 || audio.SampleRate == TargetRate)
        {
            return true;
        }
        if (!ResampleChannels(audio, outError))
        {
            audio = {};
            return false;
        }
        return true;
    }
    catch (const std::bad_alloc&)
    {
        audio = {};
        return Fail(outError, "サンプルレート変換に必要なメモリを確保できません。");
    }

    bool QuantizeImportedAudioToPcm16(ImportedAudio& audio, VariableArray<uint8_t>& outPcmBytes, AnsiString& outError)
    try
    {
        outPcmBytes.clear();
        outError.clear();
        if (!ValidateChannels(audio, outError))
        {
            return false;
        }
        const size_t channelCount = audio.Channels.size();
        const size_t blockSize = channelCount * sizeof(int16_t);
        if (audio.FrameCount > outPcmBytes.max_size() / blockSize)
        {
            return Fail(outError, "PCM16 のバイト数が配列に収まる上限を超えます。");
        }
        const float* channels[2] = {audio.Channels.front().data(), audio.Channels.back().data()};
        outPcmBytes.resize(static_cast<size_t>(audio.FrameCount) * blockSize);
        uint8_t* destination = outPcmBytes.data();
        Random::RandomStream random(DitherSeed, DitherStreamId);
        uint64_t clipped = 0;
        for (size_t frame = 0; frame < audio.FrameCount; ++frame)
        {
            for (size_t channel = 0; channel < channelCount; ++channel)
            {
                const double sample = channels[channel][frame];
                if (!std::isfinite(sample))
                {
                    outPcmBytes.clear();
                    return Fail(outError, "NaN または無限大のサンプルは PCM16 に変換できません。");
                }
                if (std::abs(sample) > 1.0)
                {
                    ++clipped;
                }
                double value = sample * 32768.0;
                if (!audio.bPcm16Exact)
                {
                    const double r1 = random.NextFloat01();
                    const double r2 = random.NextFloat01();
                    value = std::floor(value + (r1 - r2) + 0.5);
                }
                const auto pcm = static_cast<int16_t>(std::clamp(value, -32768.0, 32767.0));
                const auto bits = static_cast<uint16_t>(pcm);
                *destination++ = static_cast<uint8_t>(bits & 0xFFu);
                *destination++ = static_cast<uint8_t>(bits >> 8);
            }
        }
        if (clipped)
        {
            audio.Warnings.emplace_back("振幅の絶対値が 1.0 を超えたサンプルが " + Decimal(clipped) + " 件あります。");
        }
        return true;
    }
    catch (const std::bad_alloc&)
    {
        outPcmBytes.clear();
        return Fail(outError, "PCM16 への変換に必要なメモリを確保できません。");
    }
} // namespace NorvesLib::Tools::AssetCook

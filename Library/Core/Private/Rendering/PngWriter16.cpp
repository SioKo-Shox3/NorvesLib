// グレー・RGB・RGBA の 16bit・8bit の PNG を、行のフィルタ 0・stb の zlib・自前の CRC32 で作り、一時ファイルから置き換えて書く。
#include "Rendering/PngWriter16.h"

#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <Windows.h>

// stb_image_write の実装（stb_image_write_impl.cpp）が外部リンケージで定義する zlib の圧縮。
// 宣言は実装の節の中にしか無いのでここで宣言する。返るバッファは free で放す。
extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // stb の PNG の書き出しと同じ既定の圧縮の品質。
        constexpr int ZlibQuality = 8;

        // CRC32（多項式 0xEDB88320）の表を最初の呼び出しで作る。
        const uint32_t* GetCrc32Table()
        {
            struct Crc32Table
            {
                uint32_t Values[256];
                Crc32Table()
                {
                    for (uint32_t index = 0u; index < 256u; ++index)
                    {
                        uint32_t value = index;
                        for (int bit = 0; bit < 8; ++bit)
                        {
                            value = (value & 1u) != 0u ? 0xEDB88320u ^ (value >> 1u) : value >> 1u;
                        }
                        Values[index] = value;
                    }
                }
            };
            static const Crc32Table table;
            return table.Values;
        }

        uint32_t UpdateCrc32(uint32_t crc, const uint8_t* data, size_t length)
        {
            const uint32_t* table = GetCrc32Table();
            for (size_t index = 0u; index < length; ++index)
            {
                crc = table[(crc ^ data[index]) & 0xFFu] ^ (crc >> 8u);
            }
            return crc;
        }

        void AppendBigEndian32(Container::VariableArray<uint8_t>& out, uint32_t value)
        {
            out.push_back(static_cast<uint8_t>(value >> 24u));
            out.push_back(static_cast<uint8_t>(value >> 16u));
            out.push_back(static_cast<uint8_t>(value >> 8u));
            out.push_back(static_cast<uint8_t>(value));
        }

        // 長さ（ビッグエンディアン）→ 型 → データ → CRC32（型 + データ）の 1 チャンクを足す。
        void AppendChunk(Container::VariableArray<uint8_t>& out, const char type[4], const uint8_t* data, uint32_t length)
        {
            AppendBigEndian32(out, length);
            const size_t typeOffset = out.size();
            for (int index = 0; index < 4; ++index)
            {
                out.push_back(static_cast<uint8_t>(type[index]));
            }
            for (uint32_t index = 0u; index < length; ++index)
            {
                out.push_back(data[index]);
            }
            const uint32_t crc = UpdateCrc32(0xFFFFFFFFu, out.data() + typeOffset, 4u + static_cast<size_t>(length));
            AppendBigEndian32(out, crc ^ 0xFFFFFFFFu);
        }

        // 寸法と標本の数を確かめ、各行の先頭にフィルタ 0 を置いた圧縮前の走査線を作って PNG にする。
        // bytesPerSample は 1 か 2（2 はビッグエンディアン）。
        bool EncodePngCommon(uint32_t width, uint32_t height, PngColorType colorType, uint32_t bytesPerSample,
                             const void* samples, size_t sampleCount, Container::VariableArray<uint8_t>& outPng)
        {
            outPng.clear();
            uint32_t channels = 0u;
            uint8_t pngColorType = 0u;
            switch (colorType)
            {
            case PngColorType::Gray:
                channels = 1u;
                break;
            case PngColorType::Rgb:
                channels = 3u;
                pngColorType = 2u;
                break;
            case PngColorType::Rgba:
                channels = 4u;
                pngColorType = 6u;
                break;
            }
            const uint64_t rowBytes = static_cast<uint64_t>(width) * channels * bytesPerSample + 1u;
            if (width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX || !samples ||
                channels == 0u ||
                rowBytes > static_cast<uint64_t>(std::numeric_limits<int>::max()) / height ||
                static_cast<uint64_t>(width) * height * channels != sampleCount)
            {
                NORVES_LOG_ERROR("PngWriter16", "PNGの書き出し条件が無効です");
                return false;
            }

            const uint64_t rawBytes = rowBytes * height;
            Container::VariableArray<uint8_t> raw(static_cast<size_t>(rawBytes));
            const size_t samplesPerRow = static_cast<size_t>(width) * channels;
            for (uint32_t y = 0u; y < height; ++y)
            {
                uint8_t* row = raw.data() + static_cast<size_t>(y) * static_cast<size_t>(rowBytes);
                row[0] = 0u;
                const size_t sourceOffset = static_cast<size_t>(y) * samplesPerRow;
                if (bytesPerSample == 2u)
                {
                    const uint16_t* source = static_cast<const uint16_t*>(samples) + sourceOffset;
                    for (size_t index = 0u; index < samplesPerRow; ++index)
                    {
                        row[1u + index * 2u] = static_cast<uint8_t>(source[index] >> 8u);
                        row[2u + index * 2u] = static_cast<uint8_t>(source[index] & 0xFFu);
                    }
                }
                else
                {
                    std::memcpy(row + 1u, static_cast<const uint8_t*>(samples) + sourceOffset, samplesPerRow);
                }
            }

            int compressedLength = 0;
            unsigned char* compressed = stbi_zlib_compress(raw.data(), static_cast<int>(rawBytes),
                                                           &compressedLength, ZlibQuality);
            if (!compressed || compressedLength <= 0)
            {
                std::free(compressed);
                NORVES_LOG_ERROR("PngWriter16", "PNGの圧縮に失敗しました");
                return false;
            }

            static constexpr uint8_t Signature[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
            for (uint8_t value : Signature)
            {
                outPng.push_back(value);
            }
            uint8_t ihdr[13] = {};
            ihdr[0] = static_cast<uint8_t>(width >> 24u);
            ihdr[1] = static_cast<uint8_t>(width >> 16u);
            ihdr[2] = static_cast<uint8_t>(width >> 8u);
            ihdr[3] = static_cast<uint8_t>(width);
            ihdr[4] = static_cast<uint8_t>(height >> 24u);
            ihdr[5] = static_cast<uint8_t>(height >> 16u);
            ihdr[6] = static_cast<uint8_t>(height >> 8u);
            ihdr[7] = static_cast<uint8_t>(height);
            ihdr[8] = static_cast<uint8_t>(bytesPerSample * 8u);
            ihdr[9] = pngColorType;
            ihdr[10] = 0u; // 圧縮: deflate
            ihdr[11] = 0u; // フィルタの方式: 適応フィルタ（各行はフィルタ 0）
            ihdr[12] = 0u; // インターレース無し
            AppendChunk(outPng, "IHDR", ihdr, 13u);
            AppendChunk(outPng, "IDAT", compressed, static_cast<uint32_t>(compressedLength));
            AppendChunk(outPng, "IEND", nullptr, 0u);
            std::free(compressed);
            return true;
        }

        // 同じ場所の一時ファイル <path>.<pid>.<seq>.tmp に書いてから置き換える。失敗したら一時ファイルを消す。
        bool WriteBytesReplacing(const Container::String& path, const Container::VariableArray<uint8_t>& bytes)
        {
            if (path.empty())
            {
                NORVES_LOG_ERROR("PngWriter16", "PNGの出力先が空です");
                return false;
            }
            static std::atomic<uint32_t> temporarySequence{0};
            const uint32_t sequence = temporarySequence.fetch_add(1, std::memory_order_relaxed);
            char temporarySuffix[32];
            std::snprintf(temporarySuffix, sizeof(temporarySuffix), ".%lu.%u.tmp",
                          static_cast<unsigned long>(GetCurrentProcessId()), sequence);
            const Container::String temporaryPath = path + temporarySuffix;

            std::FILE* file = Platform::OpenFileUtf8(temporaryPath, "wb");
            const bool bTemporaryCreated = file != nullptr;
            bool bSuccess = false;
            if (bTemporaryCreated)
            {
                bSuccess = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
                bSuccess = std::fclose(file) == 0 && bSuccess;
            }
            if (bSuccess)
            {
                bSuccess = Platform::MoveFileReplace(temporaryPath, path).bSuccess;
            }
            if (!bSuccess)
            {
                if (bTemporaryCreated)
                {
                    Platform::DeleteFileIfExists(temporaryPath);
                }
                NORVES_LOG_ERROR("PngWriter16", "PNGの書き出しに失敗しました");
                return false;
            }
            return true;
        }
    }

    bool EncodePng16(uint32_t width, uint32_t height, PngColorType colorType,
                     const uint16_t* samples, size_t sampleCount, Container::VariableArray<uint8_t>& outPng)
    {
        return EncodePngCommon(width, height, colorType, 2u, samples, sampleCount, outPng);
    }

    bool EncodePng8(uint32_t width, uint32_t height, PngColorType colorType,
                    const uint8_t* samples, size_t sampleCount, Container::VariableArray<uint8_t>& outPng)
    {
        return EncodePngCommon(width, height, colorType, 1u, samples, sampleCount, outPng);
    }

    bool WritePng16(const Container::String& path, uint32_t width, uint32_t height, PngColorType colorType,
                    const uint16_t* samples, size_t sampleCount)
    {
        Container::VariableArray<uint8_t> png;
        return EncodePng16(width, height, colorType, samples, sampleCount, png) && WriteBytesReplacing(path, png);
    }

    bool WritePng8(const Container::String& path, uint32_t width, uint32_t height, PngColorType colorType,
                   const uint8_t* samples, size_t sampleCount)
    {
        Container::VariableArray<uint8_t> png;
        return EncodePng8(width, height, colorType, samples, sampleCount, png) && WriteBytesReplacing(path, png);
    }
}

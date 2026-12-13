// 任意の名前・チャンネルの float32 と half の画像を TinyEXR v3 の ZIP の走査線へ書き込み、完成後に公開する。
#include "Rendering/ExrImageWriter.h"

#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <Windows.h>

#include "exr.h"

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr uint32_t ScanlinesPerBlock = 16u;
        constexpr uint32_t MaxExrImageChannels = 64u;
        constexpr size_t MaxExrChannelNameLength = 31u;

        struct ExrFileSink
        {
            std::FILE* File = nullptr;
            exr_result CloseResult = EXR_SUCCESS;
        };

        exr_result WriteExrFile(void* user, const void* data, size_t length)
        {
            auto& sink = *static_cast<ExrFileSink*>(user);
            if (length != 0 && std::fwrite(data, 1, length, sink.File) != length)
            {
                return EXR_ERROR_IO;
            }
            return EXR_SUCCESS;
        }

        exr_result SeekExrFile(void* user, uint64_t offset)
        {
            auto& sink = *static_cast<ExrFileSink*>(user);
            if (offset > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
            {
                return EXR_ERROR_IO;
            }
            return _fseeki64(sink.File, static_cast<int64_t>(offset), SEEK_SET) == 0
                       ? EXR_SUCCESS : EXR_ERROR_IO;
        }

        exr_result CloseExrFile(void* user)
        {
            auto& sink = *static_cast<ExrFileSink*>(user);
            sink.CloseResult = std::fclose(sink.File) == 0 ? EXR_SUCCESS : EXR_ERROR_IO;
            sink.File = nullptr;
            return sink.CloseResult;
        }

        // チャンネル名が 1〜31 文字の印字できる ASCII なら true。
        bool IsValidChannelName(const char* name)
        {
            if (!name)
            {
                return false;
            }
            size_t length = 0u;
            for (; name[length] != '\0'; ++length)
            {
                const unsigned char ch = static_cast<unsigned char>(name[length]);
                if (length >= MaxExrChannelNameLength || ch < 0x20u || ch >= 0x7Fu)
                {
                    return false;
                }
            }
            return length != 0u;
        }

        bool AreChannelsValid(uint64_t pixelCount, const ExrImageChannel* channels, uint32_t channelCount)
        {
            if (!channels || channelCount == 0u || channelCount > MaxExrImageChannels)
            {
                return false;
            }
            for (uint32_t index = 0u; index < channelCount; ++index)
            {
                const ExrImageChannel& channel = channels[index];
                if (!IsValidChannelName(channel.Name) || !channel.Pixels || channel.PixelStride == 0u ||
                    (channel.Type != ExrPixelType::Float32 && channel.Type != ExrPixelType::Half))
                {
                    return false;
                }
                // 最後の画素の添字が size_t に収まることを確かめる。
                if (static_cast<uint64_t>(channel.PixelStride) >
                    static_cast<uint64_t>(std::numeric_limits<size_t>::max()) / pixelCount)
                {
                    return false;
                }
                for (uint32_t previous = 0u; previous < index; ++previous)
                {
                    if (std::strcmp(channels[previous].Name, channel.Name) == 0)
                    {
                        return false;
                    }
                }
            }
            return true;
        }
    }

    bool WriteExrImage(const Container::String& path, uint32_t width, uint32_t height,
                       const ExrImageChannel* channels, uint32_t channelCount)
    {
        if (path.empty() || width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX ||
            !AreChannelsValid(static_cast<uint64_t>(width) * height, channels, channelCount))
        {
            NORVES_LOG_ERROR("ExrImageWriter", "EXRの書き出し条件が無効です");
            return false;
        }

        static std::atomic<uint32_t> temporarySequence{0};
        const uint32_t sequence = temporarySequence.fetch_add(1, std::memory_order_relaxed);
        char temporarySuffix[32];
        std::snprintf(temporarySuffix, sizeof(temporarySuffix), ".%lu.%u.tmp",
                      static_cast<unsigned long>(GetCurrentProcessId()), sequence);
        const Container::String temporaryPath = path + temporarySuffix;

        Container::VariableArray<exr_channel> exrChannels(channelCount);
        uint32_t halfChannelCount = 0u;
        for (uint32_t index = 0u; index < channelCount; ++index)
        {
            exr_channel& channel = exrChannels[index];
            channel = {};
            std::memcpy(channel.name, channels[index].Name, std::strlen(channels[index].Name) + 1u);
            channel.pixel_type = channels[index].Type == ExrPixelType::Half ? EXR_PIXEL_HALF : EXR_PIXEL_FLOAT;
            channel.x_sampling = 1;
            channel.y_sampling = 1;
            if (channels[index].Type == ExrPixelType::Half)
            {
                ++halfChannelCount;
            }
        }
        exr_header header = {};
        header.part_type = EXR_PART_SCANLINE;
        header.compression = EXR_COMPRESSION_ZIP;
        header.line_order = EXR_LINEORDER_INCREASING_Y;
        header.data_window = {0, 0, static_cast<int32_t>(width - 1u),
                              static_cast<int32_t>(height - 1u)};
        header.display_window = header.data_window;
        header.pixel_aspect_ratio = 1.0f;
        header.screen_window_width = 1.0f;
        header.num_channels = static_cast<int32_t>(channelCount);
        header.channels = exrChannels.data();

        // ブロックごとに各チャンネルを平面の配列へ詰める。half のチャンネルは別の平面へ変換して渡す。
        const size_t blockPixels = static_cast<size_t>(width) * ScanlinesPerBlock;
        Container::VariableArray<float> floatPlanes(blockPixels * channelCount);
        Container::VariableArray<uint16_t> halfPlanes(blockPixels * halfChannelCount);
        // TinyEXR は channel_rows[c] をヘッダに渡したチャンネルの並び（名前の順に並べる前）で読む。
        Container::VariableArray<const void*> channelRows(channelCount);

        ExrFileSink fileSink;
        exr_writer* rawWriter = nullptr;
        if (exr_writer_create(nullptr, &rawWriter) != EXR_SUCCESS)
        {
            NORVES_LOG_ERROR("ExrImageWriter", "TinyEXR の書き手を作成できません");
            return false;
        }
        Container::TUniquePtr<exr_writer, decltype(&exr_writer_destroy)> writer(rawWriter, &exr_writer_destroy);

        if (exr_writer_add_part(writer.get(), &header, nullptr) == EXR_SUCCESS)
        {
            fileSink.File = Platform::OpenFileUtf8(temporaryPath, "wb+");
        }
        const bool bTemporaryCreated = fileSink.File != nullptr;
        bool bSuccess = false;
        if (bTemporaryCreated)
        {
            const exr_data_sink sink{&fileSink, WriteExrFile, SeekExrFile, CloseExrFile};
            bSuccess = exr_writer_begin_stream(writer.get(), &sink, EXR_COMPRESSION_ZIP) == EXR_SUCCESS;
            if (!bSuccess)
            {
                // 開始に失敗した場合は、呼び出し側がファイルを閉じる。
                CloseExrFile(&fileSink);
            }
        }

        if (bSuccess)
        {
            for (uint32_t y = 0u; y < height && bSuccess; y += ScanlinesPerBlock)
            {
                const uint32_t rows = height - y < ScanlinesPerBlock
                                          ? height - y : ScanlinesPerBlock;
                const size_t rowPixels = static_cast<size_t>(rows) * width;
                uint32_t halfIndex = 0u;
                for (uint32_t index = 0u; index < channelCount; ++index)
                {
                    const ExrImageChannel& channel = channels[index];
                    float* plane = floatPlanes.data() + static_cast<size_t>(index) * blockPixels;
                    for (uint32_t row = 0u; row < rows; ++row)
                    {
                        for (uint32_t x = 0u; x < width; ++x)
                        {
                            const size_t source =
                                (static_cast<size_t>(y + row) * width + x) * channel.PixelStride;
                            plane[static_cast<size_t>(row) * width + x] = channel.Pixels[source];
                        }
                    }
                    if (channel.Type == ExrPixelType::Half)
                    {
                        uint16_t* halfPlane = halfPlanes.data() + static_cast<size_t>(halfIndex) * blockPixels;
                        exr_float_to_half(plane, halfPlane, rowPixels);
                        channelRows[index] = halfPlane;
                        ++halfIndex;
                    }
                    else
                    {
                        channelRows[index] = plane;
                    }
                }
                bSuccess = exr_writer_write_scanline_block(
                    writer.get(), 0, static_cast<int32_t>(y), channelRows.data()) == EXR_SUCCESS;
            }
            if (bSuccess)
            {
                // TinyEXR は close の結果を返さないため、ここで合わせて確認する。
                bSuccess = exr_writer_end_stream(writer.get()) == EXR_SUCCESS &&
                           fileSink.CloseResult == EXR_SUCCESS;
            }
        }
        // 走査線の書き込みに失敗した場合も、書き手を破棄してから一時ファイルを削除する。
        writer.reset();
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
            NORVES_LOG_ERROR("ExrImageWriter", "EXRの書き出しに失敗しました");
            return false;
        }
        return true;
    }
}

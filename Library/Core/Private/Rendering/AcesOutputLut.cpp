// EXR の画素を読み、tonemapping.frag と同じ SDR 用の LUT を CPU で補間する。
#include "Rendering/AcesOutputLut.h"

#include "Container/PointerTypes.h"
#include "Logging/LogMacros.h"
#include "Math/HalfFloat.h"
#include "Platform/PlatformFile.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "exr.h"

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // BakeAcesOutputLut.py が書くリトルエンディアンの見出し。
        struct LutHeader
        {
            char Magic[8];
            uint32_t Size;
            uint32_t Channels;
            uint32_t Format;
            uint32_t Reserved;
            float ShaperOffset;
            float ShaperMax;
        };
        static_assert(sizeof(LutHeader) == 32);

        constexpr uint32_t Rgba16F = 1;
        constexpr uint32_t MaxLutSize = 256;
        constexpr size_t BytesPerPoint = 4 * sizeof(uint16_t);
        constexpr float ShaperOffset = 0.00390625f;
        constexpr float ShaperMax = 256.0f;
        const double ShaperSpan = std::log2(ShaperMax / ShaperOffset + 1.0);

        bool IsValidLut(const AcesOutputLut& lut)
        {
            const size_t size = lut.Size;
            return size >= 2 && size <= MaxLutSize && lut.Values.size() == size * size * size * 3 &&
                   lut.ShaperOffset == ShaperOffset && lut.ShaperMax == ShaperMax;
        }

        bool FitsFloatImage(uint32_t width, uint32_t height, size_t channels)
        {
            return width > 0 && height > 0 && channels > 0 &&
                   width <= SIZE_MAX / sizeof(float) / channels / height;
        }

        void SampleLut(const AcesOutputLut& lut, const float rgb[3], float display[3])
        {
            const size_t size = lut.Size;
            size_t base[3];
            double fraction[3];
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const double value = std::isnan(rgb[axis]) ? 0.0 : std::clamp(rgb[axis], 0.0f, ShaperMax);
                const double shaped = std::clamp(std::log2(value / ShaperOffset + 1.0) / ShaperSpan, 0.0, 1.0);
                // シェーダーの半テクセル分の補正を格子の座標に戻すと、両端は 0 と N-1 になる。
                const double position = shaped * (size - 1);
                base[axis] = std::min(static_cast<size_t>(position), size - 2);
                fraction[axis] = position - base[axis];
            }

            const size_t row = size * 3;
            const size_t plane = size * row;
            const float* origin = lut.Values.data() + base[2] * plane + base[1] * row + base[0] * 3;
            for (size_t channel = 0; channel < 3; ++channel)
            {
                const float* p = origin + channel;
                const auto interpolateRow = [&](size_t offset)
                {
                    return std::lerp(static_cast<double>(p[offset]), static_cast<double>(p[offset + 3]), fraction[0]);
                };
                const double lower = std::lerp(interpolateRow(0), interpolateRow(row), fraction[1]);
                const double upper = std::lerp(interpolateRow(plane), interpolateRow(plane + row), fraction[1]);
                display[channel] = static_cast<float>(std::lerp(lower, upper, fraction[2]));
            }
        }
    } // namespace

    bool LoadAcesOutputLut(const char* path, AcesOutputLut& outLut)
    {
        if (!path || !*path)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT のファイル名が空です。");
            return false;
        }

        constexpr size_t maxBytes = sizeof(LutHeader) + BytesPerPoint * MaxLutSize * MaxLutSize * MaxLutSize;
        Container::VariableArray<uint8_t> bytes;
        const auto read = Platform::ReadFileBytes(Container::String(path), bytes, maxBytes);
        if (!read.bSuccess)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」を読み込めません。%s", path, read.Message.c_str());
            return false;
        }
        if (bytes.size() < sizeof(LutHeader))
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」の見出しが途中で切れています。", path);
            return false;
        }

        LutHeader header;
        std::memcpy(&header, bytes.data(), sizeof(header));
        if (std::memcmp(header.Magic, "NLUT3D01", sizeof(header.Magic)) != 0 ||
            header.Channels != 4 || header.Format != Rgba16F || header.Reserved != 0)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」の見出しが NLUT3D01 の RGBA16F 形式と一致しません。", path);
            return false;
        }
        const size_t size = header.Size;
        if (size < 2 || size > MaxLutSize)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」の一辺の格子点数が 2〜256 の範囲外です。", path);
            return false;
        }
        const size_t points = size * size * size;
        if (bytes.size() != sizeof(header) + points * BytesPerPoint)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」のデータの長さが格子点数と一致しません。", path);
            return false;
        }
        if (header.ShaperOffset != ShaperOffset || header.ShaperMax != ShaperMax)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」のシェーパーのオフセットまたは上限が SDR 用の値と異なります。", path);
            return false;
        }

        AcesOutputLut lut;
        lut.Size = header.Size;
        lut.ShaperOffset = header.ShaperOffset;
        lut.ShaperMax = header.ShaperMax;
        lut.Values.resize(points * 3);
        for (size_t point = 0; point < points; ++point)
        {
            uint16_t rgba[4];
            std::memcpy(rgba, bytes.data() + sizeof(header) + point * BytesPerPoint, sizeof(rgba));
            for (size_t channel = 0; channel < 4; ++channel)
            {
                const float value = Math::HalfToFloat(rgba[channel]);
                if (!std::isfinite(value))
                {
                    NORVES_LOG_ERROR("AcesOutputLut", "LUT「%s」の格子点 %zu の %c に無限大または NaN が含まれています。",
                                     path, point, "RGBA"[channel]);
                    return false;
                }
                if (channel < 3)
                {
                    lut.Values[point * 3 + channel] = value;
                }
            }
        }
        outLut = std::move(lut);
        return true;
    }

    void ApplyAcesOutputLut(const AcesOutputLut& lut, const float sceneLinear[3], float outDisplayLinear[3])
    {
        if (!IsValidLut(lut))
        {
            std::fill_n(outDisplayLinear, 3, 0.0f);
            return;
        }
        SampleLut(lut, sceneLinear, outDisplayLinear);
    }

    double EncodeSrgb(double linear)
    {
        if (std::isnan(linear) || linear <= 0.0)
        {
            return 0.0;
        }
        if (linear >= 1.0)
        {
            return 1.0;
        }
        return linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
    }

    Rgba8Image ToDisplayLdr(const AcesOutputLut& lut, const RgbaFloatImage& sceneLinear, float exposure)
    {
        const uint32_t width = sceneLinear.Width;
        const uint32_t height = sceneLinear.Height;
        if (!IsValidLut(lut) || !FitsFloatImage(width, height, 4) || width > UINT32_MAX / 4 ||
            sceneLinear.Values.size() != static_cast<size_t>(width) * height * 4)
        {
            return {};
        }

        Rgba8Image result;
        result.Width = width;
        result.Height = height;
        result.RowPitchBytes = width * 4;
        result.Pixels.resize(sceneLinear.Values.size());
        for (size_t i = 0; i < result.Pixels.size(); i += 4)
        {
            const float* pixel = sceneLinear.Values.data() + i;
            const float exposed[3] = {pixel[0] * exposure, pixel[1] * exposure, pixel[2] * exposure};
            float display[3];
            SampleLut(lut, exposed, display);
            for (size_t channel = 0; channel < 3; ++channel)
            {
                result.Pixels[i + channel] = static_cast<uint8_t>(std::lround(EncodeSrgb(display[channel]) * 255.0));
            }
            result.Pixels[i + 3] = 255;
        }
        return result;
    }

    bool ReadExrRgba(const char* path, RgbaFloatImage& outImage)
    {
        Container::VariableArray<uint8_t> bytes;
        if (!path || !*path || !Platform::ReadFileBytes(Container::String(path), bytes).bSuccess || bytes.empty())
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」を読み込めないか、ファイルが空です。", path ? path : "");
            return false;
        }

        exr_reader* rawReader = nullptr;
        const auto opened = exr_reader_open_memory(bytes.data(), bytes.size(), nullptr, &rawReader);
        Container::TUniquePtr<exr_reader, decltype(&exr_reader_close)> reader(rawReader, &exr_reader_close);
        if (opened != EXR_SUCCESS || exr_reader_parse_header(reader.get()) != EXR_SUCCESS)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」の見出しを読み込めません。", path);
            return false;
        }
        const exr_header* header = exr_reader_part_header(reader.get(), 0);
        if (!header || (header->part_type != EXR_PART_SCANLINE && header->part_type != EXR_PART_TILED) ||
            !header->channels || header->num_channels <= 0)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」の先頭に通常の走査線画像またはタイル画像がありません。", path);
            return false;
        }

        const exr_box2i& window = header->data_window;
        const int64_t width = static_cast<int64_t>(window.max_x) - window.min_x + 1;
        const int64_t height = static_cast<int64_t>(window.max_y) - window.min_y + 1;
        const size_t channels = static_cast<size_t>(header->num_channels);
        if (width <= 0 || height <= 0 || width > INT32_MAX || height > INT32_MAX ||
            !FitsFloatImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), std::max<size_t>(4, channels)))
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」の寸法または画素データの大きさが扱える範囲を超えています。", path);
            return false;
        }

        // TinyEXR はチャンネルを名前順に返す。別のチャンネルが混じっていても名前で位置を決める。
        size_t source[4] = {channels, channels, channels, channels};
        for (size_t index = 0; index < channels; ++index)
        {
            const exr_channel& channel = header->channels[index];
            // TinyEXR が間引いた成分を展開するときは、画像の左上が最初のサンプルになる。
            if (channel.x_sampling <= 0 || channel.y_sampling <= 0 ||
                window.min_x % channel.x_sampling != 0 || window.min_y % channel.y_sampling != 0)
            {
                NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」のサンプル間隔と画像の開始位置が合いません。", path);
                return false;
            }
            for (size_t component = 0; component < 4; ++component)
            {
                if (channel.name[0] == "RGBA"[component] && channel.name[1] == 0)
                {
                    source[component] = index;
                }
            }
        }
        if (source[0] == channels || source[1] == channels || source[2] == channels)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」に R、G、B のいずれかがありません。", path);
            return false;
        }

        exr_part part = {};
        const auto freePart = [](exr_part* p)
        {
            exr_part_free(nullptr, p);
        };
        Container::TUniquePtr<exr_part, decltype(freePart)> partGuard(&part, freePart);
        if (exr_reader_read_part(reader.get(), 0, &part) != EXR_SUCCESS)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」の画素を展開できません。", path);
            return false;
        }
        float* rawPixels = nullptr;
        const auto converted = exr_part_to_rgba_float(nullptr, &part, &rawPixels, nullptr, nullptr, nullptr);
        Container::TUniquePtr<float, decltype(&std::free)> pixels(rawPixels, &std::free);
        if (converted != EXR_SUCCESS || !pixels)
        {
            NORVES_LOG_ERROR("AcesOutputLut", "EXR「%s」の画素を float に変換できません。", path);
            return false;
        }

        // 変換後の配列は独立しているので、出力の確保前に元の画素とファイルを解放する。
        partGuard.reset();
        reader.reset();
        Container::VariableArray<uint8_t>().swap(bytes);

        RgbaFloatImage image;
        image.Width = static_cast<uint32_t>(width);
        image.Height = static_cast<uint32_t>(height);
        const size_t pixelCount = static_cast<size_t>(image.Width) * image.Height;
        image.Values.resize(pixelCount * 4);
        for (size_t i = 0; i < pixelCount; ++i)
        {
            const float* pixel = pixels.get() + i * channels;
            image.Values[i * 4] = pixel[source[0]];
            image.Values[i * 4 + 1] = pixel[source[1]];
            image.Values[i * 4 + 2] = pixel[source[2]];
            image.Values[i * 4 + 3] = source[3] == channels ? 1.0f : pixel[source[3]];
        }
        outImage = std::move(image);
        return true;
    }
} // namespace NorvesLib::Core::Rendering

// 連番画像と HDR の画面を線形 RGB の EXR で保存する。
#include "Rendering/PathTracingExrOutput.h"

#include "Logging/LogMacros.h"
#include "Math/HalfFloat.h"
#include "RHI/FormatInfo.h"
#include "Rendering/ColorSpaceMath.h"
#include "Rendering/ExrImageWriter.h"
#include "Rendering/FrameCaptureTypes.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool IsSafeSequenceName(const char* name)
        {
            if (!name || !name[0])
            {
                return false;
            }
            for (const unsigned char* current =
                     reinterpret_cast<const unsigned char*>(name);
                 *current; ++current)
            {
                const bool bLetter = (*current >= 'A' && *current <= 'Z') ||
                    (*current >= 'a' && *current <= 'z');
                const bool bDigit = *current >= '0' && *current <= '9';
                if (!bLetter && !bDigit && *current != '_' && *current != '-')
                {
                    return false;
                }
            }
            return true;
        }

        bool WriteLinearRgbExr(const Container::String& path, uint32_t width, uint32_t height,
                               const float* pixels, size_t pixelStride)
        {
            const ExrImageChannel channels[3] = {
                {"B", ExrPixelType::Float32, pixels + 2, pixelStride},
                {"G", ExrPixelType::Float32, pixels + 1, pixelStride},
                {"R", ExrPixelType::Float32, pixels, pixelStride}};
            return WriteExrImage(path, width, height, channels, 3u);
        }

        constexpr const char* kInvalidExrOutput = "EXRの出力条件が無効です";

        Container::String MakeExrFramePath(const char* outputDirectory, const char* sequenceName, const char* suffix)
        {
            if (!outputDirectory || !outputDirectory[0] || !IsSafeSequenceName(sequenceName))
            {
                return {};
            }
            return Container::String(outputDirectory) + "/" + sequenceName + suffix;
        }

        // 呼び出し元の関数名でログを残せるよう、失敗時は理由を、成功時は nullptr を返す。
        const char* WriteExrFrame(const Container::String& finalPath,
                                  uint32_t width, uint32_t height, const float* linearRgbaPixels,
                                  size_t floatCount, Container::String* writtenPath)
        {
            if (finalPath.empty() || !linearRgbaPixels ||
                width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX)
            {
                return kInvalidExrOutput;
            }
            const uint64_t requiredCount = static_cast<uint64_t>(width) * height * 4u;
            if (requiredCount != floatCount ||
                requiredCount > std::numeric_limits<size_t>::max())
            {
                return "RGBA画素数が寸法と一致しません";
            }
            for (size_t index = 0u; index < floatCount; ++index)
            {
                if (!std::isfinite(linearRgbaPixels[index]))
                {
                    return "非有限のRGBA画素を拒否しました";
                }
            }

            if (!WriteLinearRgbExr(finalPath, width, height, linearRgbaPixels, 4u))
            {
                return "EXRの保存に失敗しました";
            }
            if (writtenPath)
            {
                *writtenPath = finalPath;
            }
            return nullptr;
        }

        Math::Vector3 DecodeScRgb(const uint8_t* pixel)
        {
            uint16_t rgb[3];
            std::memcpy(rgb, pixel, sizeof(rgb));
            return {Math::HalfToFloat(rgb[0]), Math::HalfToFloat(rgb[1]), Math::HalfToFloat(rgb[2])};
        }

        Math::Vector3 DecodeHdr10(const uint8_t* pixel, const float* pqToLinear)
        {
            uint32_t packed;
            std::memcpy(&packed, pixel, sizeof(packed));
            return ColorSpaceMath::Rec2020ToRec709({
                pqToLinear[packed & 0x3ffu],
                pqToLinear[(packed >> 10u) & 0x3ffu],
                pqToLinear[(packed >> 20u) & 0x3ffu]});
        }
    }

    bool IsHdrPresentationCapture(const CapturedFrame& frame)
    {
        return frame.SourceKind == FrameCaptureSourceKind::BackBuffer &&
               RHI::DescribePresentationSurface(frame.Format).bHdr &&
               RHI::IsSupportedPresentationSurface({frame.ColorSpace, frame.Transfer}, frame.Format);
    }

    Container::String MakeHdrCapturePath(const Container::String& path)
    {
        for (size_t i = path.size(); i > 0; --i)
        {
            const char ch = path[i - 1];
            if (ch == '/' || ch == '\\')
            {
                break;
            }
            // ファイル名の先頭の点は名前の一部として残す。
            if (ch == '.' && i > 1 && path[i - 2] != '/' && path[i - 2] != '\\')
            {
                return path.substr(0, i - 1) + ".exr";
            }
        }
        return path + ".exr";
    }

    bool WriteCapturedFrameExr(const CapturedFrame& frame, const Container::String& path)
    {
        if (!frame.IsSuccess() || !IsHdrPresentationCapture(frame) || path.empty() ||
            frame.Width == 0u || frame.Height == 0u || frame.Width > INT32_MAX || frame.Height > INT32_MAX)
        {
            return false;
        }

        // 入力の寸法と行のバイト数は 32 ビットなので、積を 64 ビットで求める。
        const uint64_t pixelCount = static_cast<uint64_t>(frame.Width) * frame.Height;
        Container::VariableArray<float> linearRgb;
        if (frame.BytesPerPixel != RHI::GetFormatBytesPerPixel(frame.Format) ||
            frame.RowPitchBytes < static_cast<uint64_t>(frame.Width) * frame.BytesPerPixel ||
            frame.Pixels.size() < static_cast<uint64_t>(frame.RowPitchBytes) * frame.Height ||
            pixelCount > linearRgb.max_size() / 3u)
        {
            return false;
        }

        // HDR10 の各符号値を一度だけ線形に戻し、scRGB と同じ 1.0 = 80 nit にそろえる。
        const bool bHdr10 = frame.Format == RHI::Format::R10G10B10A2_UNORM;
        float pqToLinear[1024];
        if (bHdr10)
        {
            for (uint32_t code = 0; code < 1024u; ++code)
            {
                const float nits = ColorSpaceMath::PqEotf(static_cast<float>(code) / 1023.0f) * ColorSpaceMath::kPqMaxNits;
                pqToLinear[code] = nits / ColorSpaceMath::kScRgbWhiteNits;
            }
        }

        linearRgb.resize(static_cast<size_t>(pixelCount) * 3u);
        size_t nonFiniteCount = 0;
        float* output = linearRgb.data();
        for (uint32_t y = 0; y < frame.Height; ++y)
        {
            const uint8_t* pixel = frame.Pixels.data() + static_cast<size_t>(y) * frame.RowPitchBytes;
            for (uint32_t x = 0; x < frame.Width; ++x, pixel += frame.BytesPerPixel)
            {
                const Math::Vector3 rgb = bHdr10 ? DecodeHdr10(pixel, pqToLinear) : DecodeScRgb(pixel);
                for (float value : {rgb.x, rgb.y, rgb.z})
                {
                    if (!std::isfinite(value))
                    {
                        value = 0.0f;
                        ++nonFiniteCount;
                    }
                    *output++ = value;
                }
            }
        }
        if (nonFiniteCount != 0)
        {
            NORVES_LOG_WARNING("FrameCapture", "HDR 撮影の RGB 成分のうち非有限値 %zu 個を 0 に置き換えました", nonFiniteCount);
        }
        return WriteLinearRgbExr(path, frame.Width, frame.Height, linearRgb.data(), 3u);
    }

    bool WritePathTracingExrFrame(const char* outputDirectory,
                                  const char* sceneName,
                                  uint32_t seed,
                                  uint32_t samplesPerPixel,
                                  uint32_t frameIndex,
                                  uint32_t width,
                                  uint32_t height,
                                  const float* linearRgbaPixels,
                                  size_t floatCount,
                                  Container::String* writtenPath)
    {
        if (samplesPerPixel == 0u)
        {
            NORVES_LOG_ERROR("PathTracingExrOutput", kInvalidExrOutput);
            return false;
        }

        char finalSuffix[64];
        std::snprintf(finalSuffix, sizeof(finalSuffix), "_seed%08x_spp%06u_frame%06u.exr",
                      seed, samplesPerPixel, frameIndex);
        const auto path = MakeExrFramePath(outputDirectory, sceneName, finalSuffix);
        const char* error = WriteExrFrame(path, width, height,
                                          linearRgbaPixels, floatCount, writtenPath);
        if (error)
        {
            NORVES_LOG_ERROR("PathTracingExrOutput", error);
            return false;
        }
        return true;
    }

    Container::String MakeSequenceExrFramePath(const char* outputDirectory, const char* sequenceName, uint32_t frameIndex)
    {
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), "_frame%06u.exr", frameIndex);
        return MakeExrFramePath(outputDirectory, sequenceName, suffix);
    }

    bool WriteSequenceExrFrame(const char* outputDirectory,
                               const char* sequenceName,
                               uint32_t frameIndex,
                               uint32_t width,
                               uint32_t height,
                               const float* linearRgbaPixels,
                               size_t floatCount,
                               Container::String* writtenPath)
    {
        const auto path = MakeSequenceExrFramePath(outputDirectory, sequenceName, frameIndex);
        const char* error = WriteExrFrame(path, width, height,
                                          linearRgbaPixels, floatCount, writtenPath);
        if (error)
        {
            NORVES_LOG_ERROR("SequenceExrOutput", error);
            return false;
        }
        return true;
    }
}

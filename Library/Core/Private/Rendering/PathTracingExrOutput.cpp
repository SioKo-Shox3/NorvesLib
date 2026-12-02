// 有限なRGBA32F読戻しを、PT の連番の名前の規約で EXR の書き出し器へ渡して保存する。
#include "Rendering/PathTracingExrOutput.h"

#include "Logging/LogMacros.h"
#include "Rendering/ExrImageWriter.h"

#include <cmath>
#include <cstdio>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool IsSafeSceneName(const char* name)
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
        if (!outputDirectory || !outputDirectory[0] ||
            !IsSafeSceneName(sceneName) || !linearRgbaPixels ||
            samplesPerPixel == 0u || width == 0u || height == 0u ||
            width > INT32_MAX || height > INT32_MAX)
        {
            NORVES_LOG_ERROR("PathTracingExrOutput", "EXRの出力条件が無効です");
            return false;
        }
        const uint64_t requiredCount = static_cast<uint64_t>(width) * height * 4u;
        if (requiredCount != floatCount ||
            requiredCount > std::numeric_limits<size_t>::max())
        {
            NORVES_LOG_ERROR("PathTracingExrOutput", "RGBA画素数が寸法と一致しません");
            return false;
        }
        for (size_t index = 0u; index < floatCount; ++index)
        {
            if (!std::isfinite(linearRgbaPixels[index]))
            {
                NORVES_LOG_ERROR("PathTracingExrOutput", "非有限のRGBA画素を拒否しました");
                return false;
            }
        }

        // 出力先と完成パスは UTF-8 で扱う。
        char finalSuffix[64];
        std::snprintf(finalSuffix, sizeof(finalSuffix), "_seed%08x_spp%06u_frame%06u.exr",
                      seed, samplesPerPixel, frameIndex);
        const Container::String finalPath = Container::String(outputDirectory) + "/" + sceneName + finalSuffix;

        // B・G・R の float32 を RGBA の並びから取り出して書く（チャンネル名は既に名前の順）。
        const ExrImageChannel channels[3] = {
            {"B", ExrPixelType::Float32, linearRgbaPixels + 2, 4u},
            {"G", ExrPixelType::Float32, linearRgbaPixels + 1, 4u},
            {"R", ExrPixelType::Float32, linearRgbaPixels, 4u}};
        if (!WriteExrImage(finalPath, width, height, channels, 3u))
        {
            NORVES_LOG_ERROR("PathTracingExrOutput", "EXRの保存に失敗しました");
            return false;
        }
        if (writtenPath)
        {
            *writtenPath = finalPath;
        }
        return true;
    }
}

// HDR正距円筒の環境マップを読み、ラスタのIBLとパストレーサーが共有する放射輝度へ換算する。
#include "Rendering/EnvironmentMapSource.h"

#include "Debug/StartupProfile.h"
#include "Engine/NorvesEngine.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Platform/RuntimePaths.h"

#include "stb_image.h"

#include <cmath>
#include <cstdio>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    bool TryScaleEnvironmentSourceValue(float fileValue, double luminanceScale,
                                        float& outScaledValue)
    {
        if (!std::isfinite(luminanceScale) || luminanceScale < 0.0)
        {
            return false;
        }
        if (!std::isfinite(fileValue) || fileValue < 0.0f)
        {
            return false;
        }

        const double scaledValue = static_cast<double>(fileValue) * luminanceScale;
        if (!std::isfinite(scaledValue) || scaledValue < 0.0 ||
            scaledValue >= 65504.0)
        {
            return false;
        }

        outScaledValue = static_cast<float>(scaledValue);
        return true;
    }

    bool LoadEnvironmentRadianceSource(const Container::String& path, float luminanceScaleNits,
                                       Container::VariableArray<float>& outRgba,
                                       uint32_t& outWidth, uint32_t& outHeight)
    {
        Debug::ScopedStartupStage stage(Debug::StartupStageNames::IblSourceDecode);
        outRgba.clear();
        outWidth = 0u;
        outHeight = 0u;
        if (path.empty())
        {
            NORVES_LOG_WARNING("EnvironmentMap", "No environment map path specified");
            return false;
        }

        const Container::String resolvedPath = GEngine.GetRuntimePaths().ResolveAssetPath(path);

        NORVES_LOG_INFO("EnvironmentMap", "HDR の環境マップを読み込みます: %s", resolvedPath.c_str());

        int width = 0;
        int height = 0;
        int channels = 0;
        // 非 ASCII の資産のルートでも開けるよう、UTF-8 のパスで開いたファイルから読む。
        float* hdrData = nullptr;
        if (std::FILE* file = Platform::OpenFileUtf8(resolvedPath, "rb"))
        {
            hdrData = stbi_loadf_from_file(file, &width, &height, &channels, 4);
            std::fclose(file);
        }
        if (hdrData == nullptr)
        {
            NORVES_LOG_ERROR("EnvironmentMap", "HDR の環境マップを読めません");
            return false;
        }
        if (width <= 0 || height <= 0)
        {
            stbi_image_free(hdrData);
            NORVES_LOG_ERROR("EnvironmentMap", "HDR environment map has invalid dimensions");
            return false;
        }

        const double luminanceScale = static_cast<double>(luminanceScaleNits);
        if (!std::isfinite(luminanceScale) || luminanceScale < 0.0)
        {
            stbi_image_free(hdrData);
            NORVES_LOG_ERROR("EnvironmentMap", "HDR environment map scale is invalid");
            return false;
        }

        const uint32_t sourceWidth = static_cast<uint32_t>(width);
        const uint32_t sourceHeight = static_cast<uint32_t>(height);
        const size_t sourcePixelCount = static_cast<size_t>(sourceWidth) * sourceHeight;
        Container::VariableArray<float> sourceData(sourcePixelCount * 4u);
        bool bSourceValid = true;
        for (size_t pixel = 0u; pixel < sourcePixelCount && bSourceValid; ++pixel)
        {
            for (uint32_t channel = 0u; channel < 3u; ++channel)
            {
                const float fileValue = hdrData[pixel * 4u + channel];
                float scaledValue = 0.0f;
                if (!TryScaleEnvironmentSourceValue(fileValue, luminanceScale, scaledValue))
                {
                    bSourceValid = false;
                    break;
                }
                sourceData[pixel * 4u + channel] = scaledValue;
            }
            sourceData[pixel * 4u + 3u] = 1.0f;
        }
        stbi_image_free(hdrData);

        if (!bSourceValid)
        {
            NORVES_LOG_ERROR("EnvironmentMap",
                             "HDR environment source contains a negative, non-finite, or out-of-range RGB value");
            return false;
        }
        outRgba = std::move(sourceData);
        outWidth = sourceWidth;
        outHeight = sourceHeight;
        stage.SetSuccess();
        return true;
    }
}

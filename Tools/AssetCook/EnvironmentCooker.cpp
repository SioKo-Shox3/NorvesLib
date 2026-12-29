// 浮動小数の原画から環境照明を計算し、3 枚をそれぞれ NVTEX に変換する。
#include "EnvironmentCooker.h"

#include "Rendering/EnvironmentMapSource.h"
#include <cstring>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    bool CookEnvironment(ByteArray bytes, const Core::Container::AnsiString& sourceName,
                         float luminanceScaleNits, BlockQuality quality,
                         EnvironmentCookResult& out, ErrorString& error)
    {
        using namespace Core::Rendering;
        const char* extension = std::strrchr(sourceName.c_str(), '.');
        if (!extension || (_stricmp(extension, ".hdr") != 0 && _stricmp(extension, ".exr") != 0))
        {
            error = "環境マップには .hdr または .exr の画像を指定してください。";
            return false;
        }

        FloatTextureImage image;
        if (!DecodeFloatTexture({bytes.data(), bytes.size(), sourceName}, image, error))
        {
            return false;
        }
        ByteArray{}.swap(bytes);

        // 実行時と同じ行順のまま、RGB を放射輝度に換算する。
        for (size_t offset = 0; offset < image.Values.size(); offset += 4)
        {
            for (size_t channel = 0; channel < 3; ++channel)
            {
                float& value = image.Values[offset + channel];
                if (!TryScaleEnvironmentSourceValue(value, luminanceScaleNits, value))
                {
                    error = "環境マップの RGB に負の値、非有限値、または輝度倍率を掛けると範囲を超える値があります。";
                    return false;
                }
            }
            image.Values[offset + 3] = 1.0f;
        }

        EnvironmentCookResult result;
        result.Width = image.Width;
        result.Height = image.Height;
        {
            IblCpuData ibl;
            if (!ComputeIblCpuData(image.Values, image.Width, image.Height, ibl))
            {
                error = "環境マップから拡散照度と鏡面のプリフィルタを計算できませんでした。";
                return false;
            }
            result.DiffuseHalf = std::move(ibl.Diffuse);
            for (uint32_t mip = 0; mip < IblPrefilterMipCount; ++mip)
            {
                result.PrefilterHalf[mip] = std::move(ibl.PrefilterMips[mip]);
            }
        }

        TextureUsageCookParams params;
        params.Usage = TextureUsage::Hdr;
        params.Quality = quality;
        if (!CookFloatTextureToNvtex(std::move(image), params, sourceName, result.Radiance, error) ||
            !CookRgba16FMipsToNvtex({&result.DiffuseHalf, 1}, IblDiffuseWidth, IblDiffuseHeight,
                                    sourceName, result.Diffuse, error) ||
            !CookRgba16FMipsToNvtex(result.PrefilterHalf, IblWorkingWidth, IblWorkingHeight,
                                    sourceName, result.Prefilter, error))
        {
            return false;
        }
        out = std::move(result);
        return true;
    }
}

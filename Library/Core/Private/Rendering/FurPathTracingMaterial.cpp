// 毛の色を根元から毛先まで平均し、体の表面の材質に反映する。
#include "Rendering/FurPathTracingMaterial.h"
#include "Rendering/MaterialTypes.h"
#include "Rendering/MegaGeometry/MegaGeometryTypes.h"
#include <algorithm>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        float AverageAlbedoScale(const FurMaterialData& fur)
        {
            // CPU では領域の面積が分からないため、各領域に同じ重みを付ける。
            const FurRegion defaultRegion{};
            const uint32_t count = std::clamp(fur.RegionCount, 1u, FurMaxRegionCount);
            const float m = fur.Params.UndercoatAlbedoMix;
            float sum = 0.0f;
            for (uint32_t index = 0; index < count; ++index)
            {
                const FurRegion& region = fur.RegionCount == 0 ? defaultRegion : fur.Regions[index];
                const float b0 = 1.0f - region.RootDarkness;
                const float b1 = 1.0f + region.TipBrightness;
                // skinned_fur_gbuffer.frag の (b0(1-h) + b1 h)(1 - m(1-h)) を h = 0〜1 で積分する。
                sum += (b0 + b1) / 2.0f - m * (b0 / 3.0f + b1 / 6.0f);
            }
            return sum / static_cast<float>(count);
        }

        void ApplyAverageSurface(const float (&baseColor)[4], float roughness, const FurMaterialData& fur,
                                 RayTracingHitMaterialSnapshot& inOutMaterial)
        {
            inOutMaterial.AverageSurfaceRoughness = roughness >= 0.0f
                ? std::clamp(roughness, 0.0f, 1.0f) : FurPathTracingDefaultRoughness;
            inOutMaterial.RoughnessTexture = {};
            inOutMaterial.MetallicTexture = {};
            inOutMaterial.ORMTexture = {};

            const bool bUseAlbedo = baseColor[0] == 1.0f && baseColor[1] == 1.0f && baseColor[2] == 1.0f;
            const float scale = bUseAlbedo ? AverageAlbedoScale(fur) : 0.0f;
            for (uint32_t channel = 0; channel < 3u; ++channel)
            {
                // 毛の殻にはインスタンスの色を掛けない。切り抜き用のアルファはそのまま残す。
                inOutMaterial.ObjectColor[channel] = scale;
                if (bUseAlbedo)
                {
                    inOutMaterial.AverageSurfaceOffset[channel] =
                        fur.Params.UndercoatColor[channel] * fur.Params.UndercoatAlbedoMix / 2.0f;
                }
                else
                {
                    // パストレーサーは平均色を読む前に BaseColor に負の成分がないか調べる。
                    const float color = std::clamp(baseColor[channel], 0.0f, 1.0f);
                    inOutMaterial.BaseColor[channel] = color;
                    inOutMaterial.AverageSurfaceOffset[channel] = color;
                }
            }
        }
    }

    void ApplyFurPathTracingMaterial(const MaterialResourceData* materialData,
                                     RayTracingHitMaterialSnapshot& inOutMaterial)
    {
        if (!materialData || materialData->Shading != ShadingModel::Fur)
        {
            return;
        }
        ApplyAverageSurface(materialData->BaseColor, materialData->Roughness, materialData->Fur, inOutMaterial);
    }

    void ApplyFurPathTracingMaterial(const MegaGeometry::MegaMeshMaterial& material,
                                     RayTracingHitMaterialSnapshot& inOutMaterial)
    {
        if (material.Shading != ShadingModel::Fur)
        {
            return;
        }
        constexpr FurMaterialData defaultFur{};
        ApplyAverageSurface(material.BaseColor, material.Roughness, defaultFur, inOutMaterial);
    }
} // namespace NorvesLib::Core::Rendering

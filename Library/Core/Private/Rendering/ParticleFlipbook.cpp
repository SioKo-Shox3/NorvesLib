// 連番画像の写しを検査し、粒と板の描画で使う光と定数を組み立てる。
#include "Rendering/ParticleFlipbook.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/SkySunLight.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool InRange(float value, float low, float high)
        {
            return std::isfinite(value) && value >= low && value <= high;
        }

        bool CanDrawFlipbook(const ParticleFlipbookFrame& frame)
        {
            // 定義と同じ範囲を描画側でも確認する。列と行を先に調べ、積の桁あふれを防ぐ。
            if (frame.State != ParticleFlipbookState::Ready || !frame.Texture.IsValid() ||
                frame.Content > ParticleFlipbookContent::DensityTemperature ||
                frame.Interpolation > ParticleFlipbookInterpolation::Motion ||
                (frame.Interpolation == ParticleFlipbookInterpolation::Motion && !frame.MotionTexture.IsValid()) ||
                frame.Columns == 0 || frame.Columns > 64 || frame.Rows == 0 || frame.Rows > 64 ||
                frame.FrameCount == 0 || frame.FrameCount > frame.Columns * frame.Rows ||
                frame.StartFrame >= frame.FrameCount || !InRange(frame.FramesPerSecond, 0.0f, 240.0f) ||
                !InRange(frame.MotionScale[0], -4.0f, 4.0f) || !InRange(frame.MotionScale[1], -4.0f, 4.0f) ||
                !InRange(frame.DensityScale, 0.0f, 100.0f) || !InRange(frame.EmissionIntensity, 0.0f, 1.0e6f) ||
                !InRange(frame.LightScale, 0.0f, 16.0f) || !InRange(frame.Anisotropy, -0.95f, 0.95f) ||
                frame.ColorKeyCount > kParticleFlipbookMaxColorKeys)
            {
                return false;
            }
            for (float channel : frame.ScatterColor)
            {
                if (!InRange(channel, 0.0f, 1.0f))
                {
                    return false;
                }
            }
            for (uint32_t i = 0; i < frame.ColorKeyCount; ++i)
            {
                const ParticleFlipbookColorKey& key = frame.ColorKeys[i];
                if (!InRange(key.Position, 0.0f, 1.0f) || (i > 0 && key.Position <= frame.ColorKeys[i - 1].Position))
                {
                    return false;
                }
                for (float channel : key.Color)
                {
                    if (!InRange(channel, 0.0f, 64.0f))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        bool TrySetSun(const LightProxy& light, ParticleFlipbookLighting& lighting)
        {
            if (light.Type != LightType::Directional || !light.IsValid() || !std::isfinite(light.CanonicalIntensity) ||
                !std::isfinite(light.ColorR) || !std::isfinite(light.ColorG) || !std::isfinite(light.ColorB) ||
                light.ColorR < 0.0f || light.ColorG < 0.0f || light.ColorB < 0.0f)
            {
                return false;
            }

            // 体積散乱と同じ向きと照度の上限を使う。影の有無には依存しない。
            const double x = light.DirectionX, y = light.DirectionY, z = light.DirectionZ;
            const double length = std::sqrt(x * x + y * y + z * z);
            if (!std::isfinite(length) || length <= 1.0e-8)
            {
                return false;
            }
            const double intensity = (std::min)(static_cast<double>(light.CanonicalIntensity), 1.0e7);
            const float r = static_cast<float>((std::min)(light.ColorR * intensity, 1.0e8));
            const float g = static_cast<float>((std::min)(light.ColorG * intensity, 1.0e8));
            const float b = static_cast<float>((std::min)(light.ColorB * intensity, 1.0e8));
            if (r == 0.0f && g == 0.0f && b == 0.0f)
            {
                return false;
            }
            lighting.SunDirection[0] = static_cast<float>(x / length);
            lighting.SunDirection[1] = static_cast<float>(y / length);
            lighting.SunDirection[2] = static_cast<float>(z / length);
            lighting.SunIlluminance[0] = r;
            lighting.SunIlluminance[1] = g;
            lighting.SunIlluminance[2] = b;
            return true;
        }
    }

    GpuParticleFlipbookParams BuildParticleFlipbookGpuParams(const ParticleFlipbookFrame& frame,
                                                            const ParticleFlipbookLighting& lighting)
    {
        if (!CanDrawFlipbook(frame) || !std::isfinite(lighting.IblIntensity))
        {
            return {};
        }
        for (uint32_t i = 0; i < 3; ++i)
        {
            if (!std::isfinite(lighting.SunDirection[i]) ||
                !std::isfinite(lighting.SunIlluminance[i]) || lighting.SunIlluminance[i] < 0.0f ||
                !std::isfinite(lighting.AmbientRadiance[i]) || lighting.AmbientRadiance[i] < 0.0f)
            {
                return {};
            }
        }

        // 表示空間では物理単位の輝度を使わず、色の表の値をそのまま使う。
        GpuParticleFlipbookParams params{
            {frame.Columns, frame.Rows, frame.FrameCount, frame.StartFrame},
            {static_cast<uint32_t>(frame.Content), static_cast<uint32_t>(frame.Interpolation),
             frame.bLoop ? 1u : 0u, frame.ColorKeyCount},
            {frame.FramesPerSecond, frame.DensityScale, lighting.bDisplaySpace ? 1.0f : frame.EmissionIntensity, frame.Anisotropy},
            {frame.MotionScale[0], frame.MotionScale[1]},
            {frame.ScatterColor[0], frame.ScatterColor[1], frame.ScatterColor[2], frame.LightScale},
            {lighting.SunDirection[0], lighting.SunDirection[1], lighting.SunDirection[2]},
            {lighting.SunIlluminance[0], lighting.SunIlluminance[1], lighting.SunIlluminance[2]},
            {lighting.AmbientRadiance[0], lighting.AmbientRadiance[1], lighting.AmbientRadiance[2], lighting.IblIntensity},
            {}};
        for (uint32_t i = 0; i < frame.ColorKeyCount; ++i)
        {
            const ParticleFlipbookColorKey& key = frame.ColorKeys[i];
            std::copy_n(key.Color, 3, params.ColorKeys[i]);
            params.ColorKeys[i][3] = key.Position;
        }
        return params;
    }

    ParticleFlipbookLighting BuildSceneParticleFlipbookLighting(const SceneProxy* scene,
                                                               const Container::VariableArray<LightProxy>* lights,
                                                               float iblIntensity)
    {
        ParticleFlipbookLighting lighting{};
        lighting.IblIntensity = std::isfinite(iblIntensity) && iblIntensity > 0.0f ? iblIntensity : 0.0f;
        if (scene)
        {
            const float color[] = {scene->AmbientColorR, scene->AmbientColorG, scene->AmbientColorB};
            for (uint32_t i = 0; i < 3; ++i)
            {
                const float radiance = color[i] * scene->AmbientIntensity;
                lighting.AmbientRadiance[i] = std::isfinite(radiance) && radiance > 0.0f ? radiance : 0.0f;
            }
        }
        if (lights)
        {
            // 最初の有効な方向光を残し、空の太陽が見つかればそちらを優先する。
            bool hasSun = false;
            for (const LightProxy& light : *lights)
            {
                const bool isSkySun = IsSkySunLight(light);
                if ((!hasSun || isSkySun) && TrySetSun(light, lighting))
                {
                    hasSun = true;
                    if (isSkySun)
                    {
                        break;
                    }
                }
            }
        }
        return lighting;
    }

    ParticleFlipbookLighting MakeDisplayParticleFlipbookLighting()
    {
        // 画面用の板は場面の光が届かない表示空間に描くため、白い一様な光で照らす。
        ParticleFlipbookLighting lighting{};
        lighting.AmbientRadiance[0] = lighting.AmbientRadiance[1] = lighting.AmbientRadiance[2] = 1.0f;
        lighting.bDisplaySpace = true;
        return lighting;
    }
}

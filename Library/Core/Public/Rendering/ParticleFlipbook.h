// 粒と板で共有する連番画像のフレームごとの写しと描画定数。
#pragma once

#include "Container/VariableArray.h"
#include "Rendering/RenderTypes.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct LightProxy;
    struct SceneProxy;

    inline constexpr uint32_t kInvalidParticleFlipbook = 0xFFFFFFFFu;
    inline constexpr uint32_t kParticleFlipbookMaxColorKeys = 8u;

    enum class ParticleFlipbookContent : uint32_t
    {
        ColorOpacity = 0,
        DensityTemperature = 1
    };

    enum class ParticleFlipbookInterpolation : uint32_t
    {
        Hold = 0,
        Blend = 1,
        Motion = 2
    };

    enum class ParticleFlipbookState : uint8_t
    {
        Empty,
        Loading,
        Ready,
        Failed
    };

    struct ParticleFlipbookColorKey
    {
        float Position = 0.0f;
        float Color[3]{};
    };

    /// FramePacket::Scene.GpuParticles.Flipbooks に入る連番画像 1 つの写し。Ready のときだけ描ける。
    struct ParticleFlipbookFrame
    {
        ParticleFlipbookState State = ParticleFlipbookState::Empty;
        TextureHandle Texture{};
        TextureHandle MotionTexture{};
        ParticleFlipbookContent Content = ParticleFlipbookContent::ColorOpacity;
        ParticleFlipbookInterpolation Interpolation = ParticleFlipbookInterpolation::Blend;
        uint32_t Columns = 1;
        uint32_t Rows = 1;
        uint32_t FrameCount = 1;
        uint32_t StartFrame = 0;
        float FramesPerSecond = 0.0f;
        bool bLoop = true;
        float MotionScale[2] = {1.0f, 1.0f};
        float DensityScale = 4.0f;
        float EmissionIntensity = 1000.0f;
        float LightScale = 1.0f;
        float Anisotropy = 0.3f;
        float ScatterColor[3] = {0.8f, 0.8f, 0.8f};
        uint32_t ColorKeyCount = 0;
        ParticleFlipbookColorKey ColorKeys[kParticleFlipbookMaxColorKeys]{};
    };

    /// IblIntensity が正のときだけ放射照度の画像を使い、それ以外は AmbientRadiance を使う。
    struct ParticleFlipbookLighting
    {
        float SunDirection[3]{};
        float SunIlluminance[3]{};
        float AmbientRadiance[3]{};
        float IblIntensity = 0.0f;
        bool bDisplaySpace = false;
    };

    /// Common/ParticleFlipbook.glsl と同じ std140 の並び。全て 0 なら連番画像なし。
    struct alignas(16) GpuParticleFlipbookParams
    {
        uint32_t Grid[4];            // 列数、行数、コマ数、開始コマ
        uint32_t Mode[4];            // 種類、補間方式、繰り返しの有無、色の表の点数
        float Playback[4];           // 毎秒のコマ数（0 は寿命で 1 周）、密度の倍率、発光の輝度、散乱の偏り
        float MotionScale[4];        // xy は動きの値 ±1 が表すコマの幅と高さの割合。zw は予約
        float ScatterColorLight[4];  // rgb は散乱の色、w は光を受ける倍率
        float SunDirection[4];       // xyz は世界座標で光が進む単位方向。w は予約
        float SunIlluminance[4];     // rgb は太陽の照度（lux）。w は予約
        float AmbientRadianceIbl[4]; // rgb は環境光の放射輝度、w は IBL の強さ
        float ColorKeys[kParticleFlipbookMaxColorKeys][4]; // rgb は線形の色、w は温度の位置
    };

    static_assert(sizeof(GpuParticleFlipbookParams) == 256u);
    static_assert(alignof(GpuParticleFlipbookParams) == 16u);
    static_assert(offsetof(GpuParticleFlipbookParams, Grid) == 0u);
    static_assert(offsetof(GpuParticleFlipbookParams, Mode) == 16u);
    static_assert(offsetof(GpuParticleFlipbookParams, Playback) == 32u);
    static_assert(offsetof(GpuParticleFlipbookParams, MotionScale) == 48u);
    static_assert(offsetof(GpuParticleFlipbookParams, ScatterColorLight) == 64u);
    static_assert(offsetof(GpuParticleFlipbookParams, SunDirection) == 80u);
    static_assert(offsetof(GpuParticleFlipbookParams, SunIlluminance) == 96u);
    static_assert(offsetof(GpuParticleFlipbookParams, AmbientRadianceIbl) == 112u);
    static_assert(offsetof(GpuParticleFlipbookParams, ColorKeys) == 128u);

    GpuParticleFlipbookParams BuildParticleFlipbookGpuParams(const ParticleFlipbookFrame& frame,
                                                            const ParticleFlipbookLighting& lighting);
    ParticleFlipbookLighting BuildSceneParticleFlipbookLighting(const SceneProxy* scene,
                                                               const Container::VariableArray<LightProxy>* lights,
                                                               float iblIntensity);
    ParticleFlipbookLighting MakeDisplayParticleFlipbookLighting();
}

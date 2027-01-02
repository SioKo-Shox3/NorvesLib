#pragma once

#include "RHI/RHITypes.h"
#include "RHI/DeviceCapabilities.h"
#include "DrawCommand.h"
#include "Rendering/ImpostorBatch.h"
#include "Rendering/LayerImpostor.h"
#include "Rendering/DebugDrawQueue.h"
#include "Rendering/EnvironmentGpuParams.h"
#include "Rendering/RenderResourceContexts.h"
#include "Rendering/RenderGraph/RenderGraphDump.h"
#include "Rendering/RTGIContract.h"
#include "Rendering/CloudShadow.h"
#include "Rendering/SkyOcclusion.h"
#include "Rendering/WorldFieldTypes.h"
#include "Rendering/GridSimulationTypes.h"
#include "Rendering/GasSimulationTypes.h"
#include "Rendering/VirtualShadowMapClipmap.h"
#include "Rendering/VirtualShadowMapPointLights.h"
#include "FrameCommand.h"
#include "ViewportSnapshot.h"
#include "SceneRenderer.h"
#include "SceneProxy.h"
#include "Wind.h"
#include "RenderExtension/RenderExtensionData.h"
#include "Container/Containers.h"
#include <cmath>
#include <cstdint>

// 前方宣言
namespace NorvesLib::RHI
{
    class ICommandList;
    class IDevice;
    class TransientResourcePool;
    class IRenderPass;
    class IFramebuffer;
}

#if NORVES_BUILD_DEVELOPMENT
namespace NorvesLib::Core::Diagnostics
{
    struct DebugGpuFaultRequest;
}
#endif

namespace NorvesLib::Core::Rendering
{
    // 前方宣言
    class SharedResourceRegistry;
    class ShaderManager;
    class MegaGeometryPass;
    class MegaGeometryMirror;
    class PresentationPass;
    class RenderGraph;
    class IRenderGraphRecordListSource;
    class FrameResourceLane;
    struct RenderGraphExecutionResult;
    struct ShadowMapPassSettings;
    struct PointShadowSnapshot;
    struct RayTracingSceneSnapshot;
    struct GrassFieldRenderData;
#if NORVES_ENABLE_STATS
    struct DebugOverlaySelection;
    class DebugOverlayTextureNameBoard;
    class DebugOverlayProblemLog;
#endif

    struct RenderGraphDebugCapture
    {
        uint32_t TargetSceneViewId = UINT32_MAX;
        RGDumpOptions Options;
        Container::String Text;
        bool bCaptured = false;
        bool bAttempted = false;
    };

    struct DirectionalShadowShaderValues
    {
        float View[16] = {1.0f, 0.0f, 0.0f, 0.0f,
                          0.0f, 1.0f, 0.0f, 0.0f,
                          0.0f, 0.0f, 1.0f, 0.0f,
                          0.0f, 0.0f, 0.0f, 1.0f};
        float Projection[16] = {1.0f, 0.0f, 0.0f, 0.0f,
                                0.0f, 1.0f, 0.0f, 0.0f,
                                0.0f, 0.0f, 1.0f, 0.0f,
                                0.0f, 0.0f, 0.0f, 1.0f};
        uint64_t LightId = 0;
        bool bEnabled = false;
    };

    inline constexpr uint32_t PhysicalLightingShadowCascadeCount = 4u;
    inline constexpr uint32_t PhysicalLightingShadowSplitCount =
        PhysicalLightingShadowCascadeCount + 1u;

    struct CascadedDirectionalShadowShaderValues
    {
        float View[PhysicalLightingShadowCascadeCount][16] = {};
        float Projection[PhysicalLightingShadowCascadeCount][16] = {};
        float SplitDistances[PhysicalLightingShadowSplitCount] = {};
        uint32_t CascadeCount = 0;
        uint64_t LightId = 0;
        bool bEnabled = false;
    };

    struct PhysicalLightingResources
    {
        uint64_t FrameNumber = 0;
        uint32_t ViewId = UINT32_MAX;
        uint32_t ViewportId = UINT32_MAX;
        bool bActive = false;
        bool bShadowPublished = false;
        bool bLightingPublished = false;

        RHI::TexturePtr ShadowMapTexture;
        RHI::SamplerPtr ShadowSampler;
        RHI::TexturePtr ShadowMapFallbackTexture;
        RHI::SamplerPtr ShadowMapFallbackSampler;
        RHI::TexturePtr RayTracingShadowVisibilityTexture;
        bool bRayTracingShadowPublished = false;
        /** @brief 点光源のキューブシャドウ（このフレームのキューブ配列、無ければLightingPassの既定値） */
        RHI::TexturePtr PointShadowCubeTexture;
        RHI::SamplerPtr PointShadowCubeSampler;
        DirectionalShadowShaderValues DirectionalShadow;
        CascadedDirectionalShadowShaderValues CascadedShadow;
        /** @brief 太陽のクリップマップ（--shadow-method=vsm のときだけ ShadowMapPass が毎フレーム公開する。後のパス・照明が読む） */
        VirtualShadowMapClipmap SunClipmap;
        /** @brief 点光源の VSM（--point-shadow-method=vsm）の面と解像度の段の並び（VirtualShadowMapPass が毎フレーム公開する）。LightCount が 0 なら照明・影の測定はキューブのまま */
        VirtualShadowMapPointLights PointVsmLights;

        RHI::BufferPtr LightBuffer;
        uint32_t LogicalLightCount = 0;
        uint32_t LightBufferSizeBytes = 0;
        /** @brief LightBuffer の中の光源の配列の先頭（照明がフレームの持ち主から借りた切れ端のオフセット。束縛へそのまま渡す） */
        uint32_t LightBufferOffset = 0;

        RHI::TexturePtr EnvironmentRadianceTexture;
        RHI::SamplerPtr EnvironmentRadianceSampler;
        RHI::TexturePtr DiffuseIrradianceTexture;
        RHI::SamplerPtr DiffuseIrradianceSampler;
        RHI::TexturePtr PrefilteredSpecularTexture;
        RHI::SamplerPtr PrefilteredSpecularSampler;
        RHI::TexturePtr DfgLutTexture;
        RHI::SamplerPtr DfgLutSampler;
        uint32_t PrefilteredSpecularMipLevels = 0;
        float IBLIntensity = 0.0f;
        // 静的HDR環境の鏡面の放射輝度の上限（倍率を掛ける前のHDRの値。0は上限なし）。静的HDRを使うフレームだけ正
        float StaticEnvironmentMaxRadiance = 0.0f;
        bool bIBLEnabled = false;

        RHI::TexturePtr DDGIIrradianceAtlas;
        RHI::TexturePtr DDGIDistanceAtlas;
        uint32_t DDGIProbeCount = 0;
        bool bDDGIAtlasPublished = false;

        /** @brief Declare の登録順で確定するフィールドの座標。画像の公開名と組にして読む。 */
        mutable WorldFieldFrameState WorldField;

        /** @brief R6 RTGIの能力・結果・current/history履歴の公開値。 */
        RTGIResourcePublication RTGI;
        RTGIIndirectLightingSource IndirectLightingSource =
            RTGIIndirectLightingSource::Raster;
        RTGIFallbackReason IndirectLightingFallbackReason =
            RTGIFallbackReason::Disabled;

        void Begin(uint64_t frameNumber, uint32_t viewId, uint32_t viewportId)
        {
            FrameNumber = 0;
            ViewId = UINT32_MAX;
            ViewportId = UINT32_MAX;
            bActive = false;
            bShadowPublished = false;
            bLightingPublished = false;
            ShadowMapTexture.reset();
            ShadowSampler.reset();
            ShadowMapFallbackTexture.reset();
            ShadowMapFallbackSampler.reset();
            RayTracingShadowVisibilityTexture.reset();
            bRayTracingShadowPublished = false;
            PointShadowCubeTexture.reset();
            PointShadowCubeSampler.reset();
            LightBuffer.reset();
            LogicalLightCount = 0;
            LightBufferSizeBytes = 0;
            LightBufferOffset = 0;
            EnvironmentRadianceTexture.reset();
            EnvironmentRadianceSampler.reset();
            DiffuseIrradianceTexture.reset();
            DiffuseIrradianceSampler.reset();
            PrefilteredSpecularTexture.reset();
            PrefilteredSpecularSampler.reset();
            DfgLutTexture.reset();
            DfgLutSampler.reset();
            PrefilteredSpecularMipLevels = 0;
            IBLIntensity = 0.0f;
            StaticEnvironmentMaxRadiance = 0.0f;
            bIBLEnabled = false;
            DDGIIrradianceAtlas.reset();
            DDGIDistanceAtlas.reset();
            DDGIProbeCount = 0;
            bDDGIAtlasPublished = false;
            WorldField = {};
            RTGI.Clear();
            IndirectLightingSource = RTGIIndirectLightingSource::Raster;
            IndirectLightingFallbackReason = RTGIFallbackReason::Disabled;
            SunClipmap = VirtualShadowMapClipmap{};
            PointVsmLights = VirtualShadowMapPointLights{};
            CascadedShadow = CascadedDirectionalShadowShaderValues{};
            for (uint32_t index = 0; index < 16; ++index)
            {
                DirectionalShadow.View[index] = 0.0f;
                DirectionalShadow.Projection[index] = 0.0f;
            }
            DirectionalShadow.View[0] = 1.0f;
            DirectionalShadow.View[5] = 1.0f;
            DirectionalShadow.View[10] = 1.0f;
            DirectionalShadow.View[15] = 1.0f;
            DirectionalShadow.Projection[0] = 1.0f;
            DirectionalShadow.Projection[5] = 1.0f;
            DirectionalShadow.Projection[10] = 1.0f;
            DirectionalShadow.Projection[15] = 1.0f;
            DirectionalShadow.LightId = 0;
            DirectionalShadow.bEnabled = false;
            FrameNumber = frameNumber;
            ViewId = viewId;
            ViewportId = viewportId;
            bActive = true;
        }

        void PublishDirectionalShadow(const float* view,
                                      const float* projection,
                                      uint64_t lightId,
                                      bool bEnabledValue,
                                      const RHI::TexturePtr& shadowMap,
                                      const RHI::SamplerPtr& shadowSampler)
        {
            if (view != nullptr && projection != nullptr)
            {
                for (uint32_t index = 0; index < 16; ++index)
                {
                    DirectionalShadow.View[index] = view[index];
                    DirectionalShadow.Projection[index] = projection[index];
                }
            }
            DirectionalShadow.LightId = lightId;
            DirectionalShadow.bEnabled = bEnabledValue;
            ShadowMapTexture = shadowMap;
            ShadowSampler = shadowSampler;
            bShadowPublished = true;
        }

        void PublishShadowMapFallback(const RHI::TexturePtr& texture,
                                      const RHI::SamplerPtr& sampler)
        {
            ShadowMapFallbackTexture = texture;
            ShadowMapFallbackSampler = sampler;
        }

        /** @brief 光源バッファのattenuation.w（キューブの番号+1）で引くキューブ配列を公開する */
        void PublishPointShadowCubes(const RHI::TexturePtr& cubeArray,
                                     const RHI::SamplerPtr& sampler)
        {
            PointShadowCubeTexture = cubeArray;
            PointShadowCubeSampler = sampler;
        }

        void PublishRayTracingShadow(const RHI::TexturePtr& visibilityTexture,
                                     bool bEnabled)
        {
            RayTracingShadowVisibilityTexture = visibilityTexture;
            bRayTracingShadowPublished = bEnabled && static_cast<bool>(visibilityTexture);
        }

        void PublishCascadedShadow(const float* views,
                                   const float* projections,
                                   const float* splitDistances,
                                   uint32_t cascadeCount,
                                   uint64_t lightId,
                                   bool bEnabledValue)
        {
            CascadedShadow = CascadedDirectionalShadowShaderValues{};
            if (views == nullptr || projections == nullptr || splitDistances == nullptr ||
                cascadeCount != PhysicalLightingShadowCascadeCount)
            {
                return;
            }

            for (uint32_t cascadeIndex = 0;
                 cascadeIndex < PhysicalLightingShadowCascadeCount;
                 ++cascadeIndex)
            {
                for (uint32_t matrixIndex = 0; matrixIndex < 16; ++matrixIndex)
                {
                    if (!std::isfinite(views[cascadeIndex * 16u + matrixIndex]) ||
                        !std::isfinite(projections[cascadeIndex * 16u + matrixIndex]))
                    {
                        return;
                    }
                }
            }
            for (uint32_t splitIndex = 0;
                 splitIndex < PhysicalLightingShadowSplitCount;
                 ++splitIndex)
            {
                if (!std::isfinite(splitDistances[splitIndex]) ||
                    (splitIndex > 0u &&
                     splitDistances[splitIndex] <= splitDistances[splitIndex - 1u]))
                {
                    return;
                }
            }

            for (uint32_t cascadeIndex = 0;
                 cascadeIndex < PhysicalLightingShadowCascadeCount;
                 ++cascadeIndex)
            {
                for (uint32_t matrixIndex = 0; matrixIndex < 16; ++matrixIndex)
                {
                    CascadedShadow.View[cascadeIndex][matrixIndex] =
                        views[cascadeIndex * 16u + matrixIndex];
                    CascadedShadow.Projection[cascadeIndex][matrixIndex] =
                        projections[cascadeIndex * 16u + matrixIndex];
                }
            }
            for (uint32_t splitIndex = 0;
                 splitIndex < PhysicalLightingShadowSplitCount;
                 ++splitIndex)
            {
                CascadedShadow.SplitDistances[splitIndex] = splitDistances[splitIndex];
            }
            CascadedShadow.CascadeCount = cascadeCount;
            CascadedShadow.LightId = lightId;
            CascadedShadow.bEnabled = bEnabledValue &&
                cascadeCount == PhysicalLightingShadowCascadeCount;
        }

        /** @brief 太陽のクリップマップを公開する（無効な結果も渡してよい。読む側は bEnabled を見る） */
        void PublishSunClipmap(const VirtualShadowMapClipmap& clipmap)
        {
            SunClipmap = clipmap;
        }

        /** @brief 点光源の VSM の並びを公開する（灯が無いときは LightCount = 0 を渡す） */
        void PublishPointVsmLights(const VirtualShadowMapPointLights& lights)
        {
            PointVsmLights = lights;
        }

        bool HasCompleteCascadedShadow() const
        {
            return bActive && bShadowPublished && ShadowMapTexture && ShadowSampler &&
                   CascadedShadow.bEnabled &&
                   CascadedShadow.CascadeCount == PhysicalLightingShadowCascadeCount;
        }

        void PublishLighting(const RHI::BufferPtr& lightBuffer,
                             uint32_t logicalLightCount,
                             uint32_t lightBufferSizeBytes,
                             const RHI::TexturePtr& environmentRadiance,
                             const RHI::SamplerPtr& environmentRadianceSampler,
                             const RHI::TexturePtr& diffuseIrradiance,
                             const RHI::SamplerPtr& diffuseIrradianceSampler,
                             const RHI::TexturePtr& prefilteredSpecular,
                             const RHI::SamplerPtr& prefilteredSpecularSampler,
                             const RHI::TexturePtr& dfgLut,
                             const RHI::SamplerPtr& dfgLutSampler,
                             uint32_t prefilteredSpecularMipLevels,
                             float iblIntensity,
                             bool bIBLEnabledValue,
                             float staticEnvironmentMaxRadiance = 0.0f,
                             uint32_t lightBufferOffset = 0u)
        {
            LightBuffer = lightBuffer;
            LogicalLightCount = logicalLightCount;
            LightBufferSizeBytes = lightBufferSizeBytes;
            LightBufferOffset = lightBufferOffset;
            EnvironmentRadianceTexture = environmentRadiance;
            EnvironmentRadianceSampler = environmentRadianceSampler;
            DiffuseIrradianceTexture = diffuseIrradiance;
            DiffuseIrradianceSampler = diffuseIrradianceSampler;
            PrefilteredSpecularTexture = prefilteredSpecular;
            PrefilteredSpecularSampler = prefilteredSpecularSampler;
            DfgLutTexture = dfgLut;
            DfgLutSampler = dfgLutSampler;
            PrefilteredSpecularMipLevels = prefilteredSpecularMipLevels;
            IBLIntensity = iblIntensity;
            StaticEnvironmentMaxRadiance = staticEnvironmentMaxRadiance;
            bIBLEnabled = bIBLEnabledValue;
            bLightingPublished = true;
            RefreshIndirectLightingSource();
        }

        /** @brief const な Declare 文脈から、消費側の宣言に先立って座標を公開する。 */
        void PublishWorldField(const WorldFieldFrameState& state) const
        {
            WorldField = state;
        }

        void PublishDDGIAtlas(const RHI::TexturePtr& irradianceAtlas,
                              const RHI::TexturePtr& distanceAtlas,
                              uint32_t probeCount,
                              bool bEnabledValue)
        {
            DDGIIrradianceAtlas.reset();
            DDGIDistanceAtlas.reset();
            DDGIProbeCount = 0u;
            bDDGIAtlasPublished = false;
            if (!bActive || !bLightingPublished || !bEnabledValue ||
                !irradianceAtlas || !distanceAtlas || probeCount == 0u)
            {
                RefreshIndirectLightingSource();
                return;
            }

            DDGIIrradianceAtlas = irradianceAtlas;
            DDGIDistanceAtlas = distanceAtlas;
            DDGIProbeCount = probeCount;
            bDDGIAtlasPublished = true;
            RefreshIndirectLightingSource();
        }

        void ConfigureRTGI(const RTGIRayQueryCapability& capability,
                           bool bEnabledValue,
                           bool bTLASAvailable,
                           uint64_t sceneRevision,
                           uint64_t lightRevision)
        {
            RTGI.Configure(capability,
                           bEnabledValue,
                           bTLASAvailable,
                           FrameNumber,
                           sceneRevision,
                           lightRevision);
            RefreshIndirectLightingSource();
        }

        void PublishRTGI(const RTGIResult& result,
                         const RTGIHistoryResources& history)
        {
            RTGI.PublishResult(result, history);
            RefreshIndirectLightingSource();
        }

        RTGIFallbackDecision ResolveIndirectLighting() const
        {
            return RTGI.Resolve(bDDGIAtlasPublished, bIBLEnabled);
        }

        bool Matches(uint64_t frameNumber, uint32_t viewId, uint32_t viewportId) const
        {
            return bActive && FrameNumber == frameNumber && ViewId == viewId &&
                   ViewportId == viewportId;
        }

        void Invalidate()
        {
            *this = PhysicalLightingResources{};
        }

    private:
        void RefreshIndirectLightingSource()
        {
            const RTGIFallbackDecision decision = ResolveIndirectLighting();
            IndirectLightingSource = decision.Source;
            IndirectLightingFallbackReason = decision.Reason;
        }
    };

    /** @brief 空由来 IBL の 3 枚（SkyAtmospherePass が空の LUT と同じ空の model から作る）。作れなければ空で bValid が偽。 */
    struct SkyAtmosphereIblResources
    {
        /** @brief 地表から見た空の環境（視線方向の透過率込みの正距円筒）。RTGI・DDGI の不交差へ公開する。 */
        RHI::TexturePtr EnvironmentTexture;
        /** @brief 空由来の拡散照度。 */
        RHI::TexturePtr DiffuseIrradianceTexture;
        /** @brief 空由来の鏡面の前フィルタ。 */
        RHI::TexturePtr PrefilteredSpecularTexture;
        /** @brief 拡散照度の全球の平均照度（強度を掛ける前）。 */
        float AverageIrradiance[3] = {};
        bool bValid = false;

        /** @brief 公開する IBL の資源と値を既定へ戻す。 */
        void Reset()
        {
            EnvironmentTexture.reset();
            DiffuseIrradianceTexture.reset();
            PrefilteredSpecularTexture.reset();
            for (float& irradiance : AverageIrradiance)
            {
                irradiance = 0.0f;
            }
            bValid = false;
        }
    };

    struct SkyAtmosphereRenderResources
    {
        SkyAtmosphereParameters Parameters;
        RHI::TexturePtr TransmittanceTexture;
        RHI::TexturePtr RadianceTexture;
        RHI::TexturePtr SunDiskTexture;
        RHI::SamplerPtr Sampler;
        // 空気遠近の高度ごとの表（LUT と同じ空の model から作った値）
        SkyAerialProfile AerialProfile;
        /** @brief LUT と同じ空の model から作った空由来 IBL。 */
        SkyAtmosphereIblResources Ibl;
        float PreExposure = 1.0f;
        float SunDiskPreExposedLuminance = 0.0f;
        bool bSnapshotEnabled = false;
        bool bValid = false;
        bool bSunDiskSaturated = false;

        void Reset()
        {
            Parameters = SkyAtmosphereParameters{};
            TransmittanceTexture.reset();
            RadianceTexture.reset();
            SunDiskTexture.reset();
            Sampler.reset();
            AerialProfile = SkyAerialProfile{};
            Ibl.Reset();
            PreExposure = 1.0f;
            SunDiskPreExposedLuminance = 0.0f;
            bSnapshotEnabled = false;
            bValid = false;
            bSunDiskSaturated = false;
        }

        void Publish(const SkyAtmosphereParameters& parameters,
                     const RHI::TexturePtr& transmittance,
                     const RHI::TexturePtr& radiance,
                     const RHI::TexturePtr& sunDisk,
                     const RHI::SamplerPtr& sampler,
                     float preExposureValue,
                     float sunDiskValue,
                     bool bSunDiskSaturatedValue,
                     bool bValidValue)
        {
            Parameters = parameters;
            TransmittanceTexture = transmittance;
            RadianceTexture = radiance;
            SunDiskTexture = sunDisk;
            Sampler = sampler;
            PreExposure = preExposureValue;
            SunDiskPreExposedLuminance = sunDiskValue;
            bSnapshotEnabled = parameters.bEnabled;
            bValid = bValidValue;
            bSunDiskSaturated = bSunDiskSaturatedValue;
        }
    };

    /** @brief 空の遮蔽クリップマップを照明へ渡す資源。 */
    struct SkyOcclusionRenderResources
    {
        SkyOcclusionParameters Parameters;
        RHI::TexturePtr VisibilityTexture;
        RHI::TexturePtr AuxTexture;
        RHI::SamplerPtr Sampler;
        int32_t WindowOrigin[4][2] = {};
        float TexelMeters[4] = {};
        uint32_t LevelCount = 0u;
        uint32_t Resolution = 0u;
        bool bSnapshotEnabled = false;
        bool bValid = false;

        void Reset()
        {
            Parameters = SkyOcclusionParameters{};
            VisibilityTexture.reset();
            AuxTexture.reset();
            Sampler.reset();
            for (uint32_t level = 0u; level < 4u; ++level)
            {
                WindowOrigin[level][0] = 0;
                WindowOrigin[level][1] = 0;
                TexelMeters[level] = 0.0f;
            }
            LevelCount = 0u;
            Resolution = 0u;
            bSnapshotEnabled = false;
            bValid = false;
        }

        void Publish(const SkyOcclusionParameters& parameters,
                     const RHI::TexturePtr& visibility,
                     const RHI::TexturePtr& aux,
                     const RHI::SamplerPtr& sampler,
                     const int32_t windowOrigin[4][2],
                     const float texelMeters[4],
                     uint32_t levelCount,
                     uint32_t resolution,
                     bool bValidValue)
        {
            Parameters = parameters;
            VisibilityTexture = visibility;
            AuxTexture = aux;
            Sampler = sampler;
            for (uint32_t level = 0u; level < 4u; ++level)
            {
                WindowOrigin[level][0] = windowOrigin[level][0];
                WindowOrigin[level][1] = windowOrigin[level][1];
                TexelMeters[level] = texelMeters[level];
            }
            LevelCount = levelCount;
            Resolution = resolution;
            bSnapshotEnabled = parameters.bEnabled;
            bValid = bValidValue;
        }
    };

    /** @brief 雲の影のマスク（CloudShadowMaskPass が書く）を霧と照明へ渡す資源。無効・作れないフレームは bValid が偽。 */
    struct CloudShadowRenderResources
    {
        CloudShadowParameters Parameters; // Sanitize 済み
        RHI::TexturePtr MaskTexture; // R32_SFLOAT 256²。texel の列が雲の底の平面の X、行が Z
        RHI::SamplerPtr Sampler; // 線形・端で止める
        float CenterX = 0.0f;
        float CenterZ = 0.0f;
        float ExtentMeters = 0.0f;
        Math::Vector3 SunDirection = Math::Vector3::Zero; // 太陽へ向かう向き（正規化済み）
        float BottomAltitudeMeters = 0.0f;
        bool bValid = false;

        void Reset()
        {
            Parameters = CloudShadowParameters{};
            MaskTexture.reset();
            Sampler.reset();
            CenterX = 0.0f;
            CenterZ = 0.0f;
            ExtentMeters = 0.0f;
            SunDirection = Math::Vector3::Zero;
            BottomAltitudeMeters = 0.0f;
            bValid = false;
        }

        void Publish(const CloudShadowParameters& parameters,
                     const RHI::TexturePtr& maskTexture,
                     const RHI::SamplerPtr& sampler,
                     float centerX, float centerZ, float extentMeters,
                     const Math::Vector3& sunDirection, float bottomAltitudeMeters)
        {
            Parameters = parameters;
            MaskTexture = maskTexture;
            Sampler = sampler;
            CenterX = centerX;
            CenterZ = centerZ;
            ExtentMeters = extentMeters;
            SunDirection = sunDirection;
            BottomAltitudeMeters = bottomAltitudeMeters;
            bValid = true;
        }
    };

    /**
     * @brief 真上からの雨の遮蔽の深度マップを後続のパスへ渡す資源。
     *
     * 深度 =（TopY − y）÷ RangeMeters、1.0 は上が開けている。
     * u =（x − OriginX）÷ CoverageMeters、v =（z − OriginZ）÷ CoverageMeters。
     * テクセルの列が X、行が Z。OriginX・OriginZ は窓の最小角のワールド座標（m）。
     * 一致しない・無効のときは、引く側が「開けている」として扱う。
     */
    struct OverheadHeightMapResources
    {
        uint64_t FrameNumber = 0;
        uint32_t ViewId = UINT32_MAX;
        uint32_t ViewportId = UINT32_MAX;
        bool bActive = false;

        RHI::TexturePtr Texture;
        RHI::SamplerPtr Sampler;
        float OriginX = 0.0f;
        float OriginZ = 0.0f;
        float TexelMeters = 0.0f;
        float CoverageMeters = 0.0f;
        uint32_t Resolution = 0u;
        float TopY = 0.0f;
        float RangeMeters = 0.0f;
        /** @brief 描いた中身があるか。 */
        bool bValid = false;

        void Publish(uint64_t frameNumber,
                     uint32_t viewId,
                     uint32_t viewportId,
                     const RHI::TexturePtr& texture,
                     const RHI::SamplerPtr& sampler,
                     float originX,
                     float originZ,
                     float texelMeters,
                     float coverageMeters,
                     uint32_t resolution,
                     float topY,
                     float rangeMeters,
                     bool bValidValue)
        {
            FrameNumber = frameNumber;
            ViewId = viewId;
            ViewportId = viewportId;
            bActive = true;
            Texture = texture;
            Sampler = sampler;
            OriginX = originX;
            OriginZ = originZ;
            TexelMeters = texelMeters;
            CoverageMeters = coverageMeters;
            Resolution = resolution;
            TopY = topY;
            RangeMeters = rangeMeters;
            bValid = bValidValue;
        }

        bool Matches(uint64_t frameNumber, uint32_t viewId, uint32_t viewportId) const
        {
            return bActive && bValid && Texture && FrameNumber == frameNumber &&
                   ViewId == viewId && ViewportId == viewportId;
        }

        void Invalidate()
        {
            *this = OverheadHeightMapResources{};
        }
    };

    /**
     * @brief View描画コンテキスト
     *
     * View::Render()に渡される描画実行に必要なリソースの参照をまとめた構造体。
     * 各Viewはこのコンテキストからコマンドリスト・一時リソースプール等にアクセスします。
     *
     * 責務:
     * - RHIコマンドリストへの参照提供
     * - TransientResourcePool（一時レンダーターゲット等）への参照提供
     * - View間共有リソースレジストリへの参照提供
     * - フレーム・タイミング情報の提供
     * - 現在のレンダーパス/フレームバッファ情報（SwapChain直接描画用）
     */
    struct ViewRenderContext
    {
        PhysicalLightingResources PhysicalLighting;
        SkyAtmosphereRenderResources SkyAtmosphere;
        SkyOcclusionRenderResources SkyOcclusion;
        CloudShadowRenderResources CloudShadow;
        OverheadHeightMapResources OverheadHeightMap;

        // ========================================
        // RHIリソース
        // ========================================

        /** @brief 描画コマンド記録先 */
        RHI::ICommandList *CommandList = nullptr;

        /** @brief RHIデバイス */
        RHI::IDevice *Device = nullptr;

        /** @brief フレーム内一時リソースプール（レンダーターゲット等） */
        RHI::TransientResourcePool *TransientPool = nullptr;

        /** @brief FramePacket::InstanceDataをアップロードしたSSBO（P6以降で消費） */
        RHI::BufferPtr InstanceDataBuffer;

        // ========================================
        // 共有リソース
        // ========================================

        /** @brief View間でリソースを共有するためのレジストリ */
        SharedResourceRegistry *SharedResources = nullptr;

        /** @brief フレーム実行中だけ有効なレンダリングリソースドメイン */
        /** @brief RenderThread-owned GPU skinned mesh store */
        SkinnedMeshResources* SkinnedMeshes = nullptr;

        RenderResourceFrameContext Resources;

        /** @brief シェーダーアセットの読み込み・コンパイル・キャッシュ管理 */
        ShaderManager *ShaderMgr = nullptr;

        /** @brief デバイス能力情報（Neural Shaders / Mega Geometry等の判定用） */
        const RHI::DeviceCapabilities *Capabilities = nullptr;

        /** @brief メインカメラ情報（ビュー/プロジェクション行列計算用） */
        const CameraProxy *MainCamera = nullptr;

        /** @brief 前フレームのメインカメラ履歴（FramePacket所有、velocity用） */
        const CameraProxy *PreviousMainCamera = nullptr;

        /** @brief FramePacketが所有する空パラメータのスナップショット（未接続時は無効） */
        const SceneProxy *SnapshotScene = nullptr;

        /** @brief スナップショットから拡張の値を借用する。未接続または一致する値が無ければ nullptr。 */
        template <typename T>
        const T* FindExtension(const RenderExtensionDataKey<T>& key) const
        {
            return SnapshotScene ? FindRenderExtensionValue(SnapshotScene->Extensions, key) : nullptr;
        }

        /** @brief スナップショットから拡張の配列を借用する。未接続または一致する配列が無ければ空。 */
        template <typename T>
        Container::Span<const T> FindExtensionArray(const RenderExtensionDataKey<T>& key) const
        {
            return SnapshotScene ? FindRenderExtensionArray(SnapshotScene->Extensions, key) : Container::Span<const T>{};
        }

        /** @brief FramePacketが所有するRT scene snapshot */
        const RayTracingSceneSnapshot* SnapshotRayTracingScene = nullptr;
        float SnapshotDeltaTime = 0.0f;

        /**
         * @brief velocity の物体の前の変換が指すゲームのフレーム番号と、描いた物体がすべてそのフレームを指すか
         *
         * 描画がゲームのフレームを飛ばしたとき、RenderThread が最後に描いたフレームへ付け替えた結果
         * （RenderedObjectHistory）。TAA は履歴を書いたフレームと一致するときだけ履歴を使う。
         */
        uint64_t PreviousObjectStateFrameNumber = 0;
        bool bPreviousObjectStateComplete = false;

        /**
         * @brief velocity の前のカメラ（PreviousMainCamera）が指すゲームのフレーム番号
         *
         * パケットの前のカメラは直前のゲームのフレームのもの。描画がフレームを飛ばし、TAA が前のカメラを
         * 履歴を書いたフレームのものへ差し替えたときはそのフレーム。前のカメラが無ければ UINT64_MAX。
         * RTGI は、これと物体の前の変換が自分の履歴のフレームを指すときだけ、飛んだフレームでも履歴を使う。
         */
        uint64_t PreviousCameraFrameNumber = UINT64_MAX;

        /** @brief FramePacketから値コピーしたscene/light revision。 */
        uint64_t SceneRevision = 0;
        uint64_t LightRevision = 0;

        /** @brief FramePacketのRTGI有効化とTLAS完全性。 */
        bool bRTGIEnabled = true;
        bool bRTGITLASAvailable = false;
        /** @brief RTGIの拡散の光線が影を落とさない不透明物体にも当たるか（FramePacket の同名の値）。 */
        bool bRTGINonShadowCasterOcclusion = false;
        RTGIRayQueryCapability RTGICapability;

        /** @brief SnapshotScene未接続時に使用する空パラメータ値 */
        SkyAtmosphereParameters SkyAtmosphereSnapshot;

        /** @brief 現在描画中のViewportスナップショット（新描画フロー用） */
        const ViewportRenderPlan *CurrentViewport = nullptr;

        /** @brief 現在描画中のViewportに対応するカメラ */
        const CameraProxy *CurrentCamera = nullptr;

        // ========================================
        // DrawCommand / Proxyスナップショット（FramePacketから指す、RenderThread読み取り専用）
        // ========================================

        /** @brief FramePacket::DrawCommands実体配列（範囲ビューの基準） */
        const Container::VariableArray<DrawCommand> *SnapshotDrawCommandSource = nullptr;

        /** @brief 全DrawCommandスナップショット（GameThreadが生成、パスが読み取る） */
        DrawCommandView SnapshotDrawCommands;

        /** @brief デバッグライン頂点スナップショット（FramePacket::DebugLineVerticesを指す） */
        const Container::VariableArray<DebugLineVertex> *SnapshotDebugLineVertices = nullptr;

#if NORVES_BUILD_DEVELOPMENT
        /** @brief このフレームの GPU 故障の指示（FramePacket::DebugGpuFault を指す） */
        const Diagnostics::DebugGpuFaultRequest *DebugGpuFault = nullptr;
#endif

#if NORVES_ENABLE_STATS
        /** @brief このフレームの名前つきテクスチャのデバッグ表示の選択（FramePacket::DebugOverlay を指す。RenderThread 読み取り専用） */
        const DebugOverlaySelection *DebugOverlay = nullptr;

        /** @brief 描画のグラフの名前つきテクスチャの一覧を書く板（一覧を求められたフレームだけ非 null） */
        DebugOverlayTextureNameBoard *DebugOverlayTextureNames = nullptr;

        /** @brief 各ビューのデバッグ表示の報告を足す先（RenderingCoordinator のメンバを指す。null なら報告しない） */
        DebugOverlayProblemLog *DebugOverlayResults = nullptr;
#endif

        /** @brief 深度を無視して重ねるデバッグの線の頂点のスナップショット（FramePacket::DebugOverlayLineVertices を指す） */
        const Container::VariableArray<DebugLineVertex> *SnapshotDebugOverlayLineVertices = nullptr;

        /** @brief 草・低木の株の束と風のスナップショット（FramePacket::Scene.Foliage を指す） */
        const FoliageScene *SnapshotFoliage = nullptr;

        /** @brief 草の場のスナップショット（FramePacket::GrassField を指す。草の場が無いフレームは nullptr） */
        const GrassFieldRenderData *SnapshotGrassField = nullptr;

        /** @brief パケット所有の世界フィールド干渉子の配列を借用する読み取り専用ポインタ。 */
        const Container::VariableArray<WorldFieldInteractor>* SnapshotWorldFieldInteractors = nullptr;

        /** @brief 枯れ度の源のスナップショット（FramePacket::WorldFieldDrynessSources を指す）。 */
        const Container::VariableArray<WorldFieldDrynessSource>* SnapshotWorldFieldDrynessSources = nullptr;

        /** @brief このフレームの FramePacket::GasScene を指す。 */
        const GasSimulationScene* SnapshotGasScene = nullptr;

        /** @brief 手置きの水たまりの源のスナップショット（FramePacket::WorldFieldPuddleSources を指す）。 */
        const Container::VariableArray<WorldFieldPuddleSource>* SnapshotWorldFieldPuddleSources = nullptr;

        /** @brief FramePacket が所有する格子計算の設定と入力を読み取る。 */
        const Container::VariableArray<GridSimulationFrameInput>* SnapshotGridSimulationInputs = nullptr;

        /** @brief 帯の頂点と描画範囲のスナップショット（FramePacket::Scene.RibbonTrails を指す） */
        const RibbonTrailScene *SnapshotRibbonTrails = nullptr;
        /** @brief 箱で投影するデカールの一覧（FramePacket::Scene.Decals を指す） */
        const DecalScene *SnapshotDecals = nullptr;

        /** @brief 歪みの源の一覧（FramePacket::Scene.Distortions を指す） */
        const DistortionScene *SnapshotDistortions = nullptr;

        /** @brief 不透明DrawCommandスナップショット */
        DrawCommandView SnapshotOpaqueCommands;

        /** @brief 半透明DrawCommandスナップショット */
        DrawCommandView SnapshotTransparentCommands;

        /** @brief 現在描画中のViewportに対応する全DrawCommand */
        DrawCommandView CurrentDrawCommands;

        /** @brief 現在描画中のViewportに対応する不透明DrawCommand */
        DrawCommandView CurrentOpaqueCommands;

        /** @brief 現在描画中のViewportに対応する半透明DrawCommand */
        DrawCommandView CurrentTransparentCommands;

        /** @brief MeshProxyスナップショット（FramePacket::Scene.MeshProxiesを指す） */
        /** @brief FramePacket所有のskinned mesh frame lease */
        const Container::VariableArray<Container::TSharedPtr<const SkinnedMeshFrameLease>>*
            SnapshotSkinnedMeshFrameLeases = nullptr;

        const Container::VariableArray<MeshProxy>* SnapshotMeshProxies = nullptr;

        /** @brief FramePacket::InstanceData（DrawCommand とインポスターの束が参照する CPU 側の値） */
        const Container::VariableArray<GPUSceneInstanceData>* SnapshotInstanceData = nullptr;

#if NORVES_ENABLE_STATS
        /** @brief 開発ビルドの撮影用 AOV が使う ObjectId 配列。添字は SnapshotInstanceData と同じ FirstInstance + i。 */
        const Container::VariableArray<uint64_t>* SnapshotInstanceObjectIds = nullptr;
#endif

        /** @brief FramePacket が所有するインポスターの束 */
        const Container::VariableArray<ImpostorBatch>* SnapshotImpostorBatches = nullptr;

        /// FramePacket が所有する太陽の影の投影物とアトラス。
        const Container::VariableArray<ImpostorShadowCaster>* SnapshotImpostorShadowCasters = nullptr;
        const Container::VariableArray<ImpostorShadowAtlas>* SnapshotImpostorShadowAtlases = nullptr;

        /** @brief 互換経路で使う主ビューのインポスターの束の範囲 */
        CommandRange SnapshotImpostorBatchRange;

        /** @brief FramePacket::Scene.SkinnedMeshProxies のanimated boundsスナップショット */
        const Container::VariableArray<SkinnedMeshProxy>* SnapshotSkinnedMeshProxies = nullptr;

        /** @brief LightProxyスナップショット（FramePacket::Scene.LightProxiesを指す） */
        const Container::VariableArray<LightProxy> *SnapshotLightProxies = nullptr;

        /**
         * @brief MegaGeometryProxyスナップショット
         *
         * 差分の同期では RenderThread の写し（MegaGeometryMirror）を指し、手で組んだパケットと --mega-scene-full-sync では
         * FramePacket::Scene.MegaGeometryProxies を指す。
         */
        const Container::VariableArray<MegaGeometryProxy> *SnapshotMegaGeometryProxies = nullptr;

        /**
         * @brief 今フレーム適用した差分で変わった MegaGeometry の席（SceneSlot。昇順・重複なし）
         *
         * 写しを読むときだけ有効（nullptr は全量の同期）。bSnapshotMegaAllChanged のときは全部の席が変わった
         * （基準の適用直後・席を持たない proxy が変わったとき）。
         */
        const Container::VariableArray<uint32_t> *SnapshotMegaChangedSlots = nullptr;
        bool bSnapshotMegaAllChanged = false;
        /** @brief 写しに差分を当てるたびに進む版（全量の同期では 0） */
        uint64_t SnapshotMegaRevision = 0;
        /** @brief 席から proxy の位置を引く写し（SnapshotMegaChangedSlots と同じく、写しを読むときだけ有効） */
        const MegaGeometryMirror *SnapshotMegaMirror = nullptr;
        /** @brief 検査 MEGA_SCENE_DELTA が有効（消費者が差分で直した結果を、作り直した結果と照合する） */
        bool bSnapshotMegaVerify = false;

        /** @brief キューブシャドウを描く点光源のスナップショット（FramePacket::PointShadowsを指す） */
        const PointShadowSnapshot* SnapshotPointShadows = nullptr;

        /** @brief 現在のViewportで実行済みのShadowMapPass設定（フレーム内借用） */
        const ShadowMapPassSettings* ActiveShadowMapSettings = nullptr;

        // ========================================
        // FrameCommand queue（mixed mode migration 用）
        // ========================================

        /** @brief FrameCommand を ICommandList に変換する唯一の実行レイヤ */
        SceneRenderer* Renderer = nullptr;

        /** @brief pass が enqueue した FrameCommand の一時キュー */
        Container::VariableArray<FrameCommand>* PendingFrameCommands = nullptr;

        /** @brief 有効な場合、ViewはRenderGraph経由でパスチェーンを実行する */
        RenderGraph* Graph = nullptr;

        /**
         * @brief Parallel のパスを区間ごとのリストへ記録するときのリストの渡し口（null なら全パスを CommandList へ Serial で記録する）
         *
         * Parallel の区間を記録したグラフは、実行の後に CommandList を最後に受け取ったリストへ差し替える。
         * 呼び手は以後の記録をその CommandList へ続ける（受け取ったリストは今の記録先の後へ提出される）。
         */
        IRenderGraphRecordListSource* RecordListSource = nullptr;

        /** @brief RenderFrame stack-owned, requested text-only graph diagnostics. */
        RenderGraphDebugCapture* DebugDumpCapture = nullptr;

        /// スワップチェーンが選んだ提示面と、表示用の符号化に使う輝度。
        RHI::PresentationSurfaceDesc PresentationSurface;
        float PaperWhiteNits = RHI::kDefaultPresentationPaperWhiteNits;
        float PeakNits = RHI::kDefaultPresentationPeakNits;

        /** @brief フレーム中だけ借用するGraph最終合成パス */
        PresentationPass* PresentationGraphPass = nullptr;

        /** @brief 現在のView/Viewportで成功したRenderGraph実行結果 */
        const RenderGraphExecutionResult* CurrentGraphExecutionResult = nullptr;

        /** @brief 現在のViewportでPresentationGraphPassがswapchain合成を担当したか */
        bool bPresentationGraphPassHandled = false;

        const CameraProxy *GetActiveCamera() const
        {
            return CurrentCamera ? CurrentCamera : MainCamera;
        }

        const CameraProxy *GetPreviousCamera() const
        {
            const CameraProxy *activeCamera = GetActiveCamera();
            // カメラの切り替えやカットをまたいで前のカメラを返さない（Docs/Architecture/CameraDiscontinuity.md）。
            return activeCamera && PreviousMainCamera &&
                           activeCamera->CameraId == PreviousMainCamera->CameraId &&
                           activeCamera->SourceCameraId == PreviousMainCamera->SourceCameraId &&
                           activeCamera->CutSerial == PreviousMainCamera->CutSerial
                       ? PreviousMainCamera
                       : nullptr;
        }

        DrawCommandView GetActiveDrawCommands() const
        {
            return CurrentViewport ? CurrentDrawCommands : SnapshotDrawCommands;
        }

        DrawCommandView GetActiveOpaqueCommands() const
        {
            return CurrentViewport ? CurrentOpaqueCommands : SnapshotOpaqueCommands;
        }

        DrawCommandView GetActiveTransparentCommands() const
        {
            return CurrentViewport ? CurrentTransparentCommands : SnapshotTransparentCommands;
        }

        /** @brief 現在のビューに属するインポスターの束を取得する */
        Container::Span<const ImpostorBatch> GetActiveImpostorBatches() const
        {
            if (!SnapshotImpostorBatches)
            {
                return {};
            }

            const CommandRange &range = CurrentViewport ? CurrentViewport->ImpostorBatchRange
                                                        : SnapshotImpostorBatchRange;
            const auto &batches = *SnapshotImpostorBatches;
            if (range.Count == 0 || range.First > batches.size() ||
                range.Count > batches.size() - range.First)
            {
                return {};
            }
            return {batches.data() + range.First, range.Count};
        }

        DebugViewMode GetActiveDebugMode() const
        {
            return CurrentViewport ? CurrentViewport->DebugMode : DebugViewMode::Normal;
        }

        uint32_t GetActiveRenderWidth() const
        {
            if (CurrentViewport && CurrentViewport->HasDrawableExtent())
            {
                return static_cast<uint32_t>(CurrentViewport->PixelRect.Width);
            }
            return RenderWidth;
        }

        uint32_t GetActiveRenderHeight() const
        {
            if (CurrentViewport && CurrentViewport->HasDrawableExtent())
            {
                return static_cast<uint32_t>(CurrentViewport->PixelRect.Height);
            }
            return RenderHeight;
        }

        float GetActiveAspectRatio() const
        {
            const uint32_t height = GetActiveRenderHeight();
            return height > 0
                       ? static_cast<float>(GetActiveRenderWidth()) / static_cast<float>(height)
                       : 1.0f;
        }

        RHI::Viewport GetActiveLocalViewport() const
        {
            const bool bHasActiveViewport = CurrentViewport && CurrentViewport->HasDrawableExtent();
            RHI::Viewport viewport;
            viewport.x = 0.0f;
            viewport.y = 0.0f;
            viewport.width = static_cast<float>(GetActiveRenderWidth());
            viewport.height = static_cast<float>(GetActiveRenderHeight());
            viewport.minDepth = bHasActiveViewport ? CurrentViewport->PixelRect.MinDepth : 0.0f;
            viewport.maxDepth = bHasActiveViewport ? CurrentViewport->PixelRect.MaxDepth : 1.0f;
            return viewport;
        }

        RHI::ScissorRect GetActiveLocalScissor() const
        {
            RHI::ScissorRect scissor;
            scissor.left = 0;
            scissor.top = 0;
            scissor.right = static_cast<int32_t>(GetActiveRenderWidth());
            scissor.bottom = static_cast<int32_t>(GetActiveRenderHeight());
            return scissor;
        }

        /**
         * @brief 内部解像度の画素から画面（スワップチェーン）の画素への倍率
         *
         * Viewport の画素の矩形は内部解像度（RenderWidth/Height）で決まる。SetRenderScale で内部解像度を
         * 画面より小さくしたとき、Upscale の後の画像を画面へ写す矩形はこの倍率で広げる。内部解像度が
         * 画面と同じか、画面の大きさが分からない（0）なら1。キャンバス（UI）のように画面解像度で
         * 計画した Viewport（計画の RenderWidth/Height が画面と同じ）も1。
         */
        float GetOutputScaleX() const
        {
            return ComputeOutputScale(ScreenWidth, RenderWidth, CurrentViewport ? CurrentViewport->RenderWidth : 0u);
        }

        float GetOutputScaleY() const
        {
            return ComputeOutputScale(ScreenHeight, RenderHeight, CurrentViewport ? CurrentViewport->RenderHeight : 0u);
        }

        static float ComputeOutputScale(uint32_t screenExtent, uint32_t renderExtent, uint32_t planExtent)
        {
            if (screenExtent == 0 || renderExtent == 0 || renderExtent == screenExtent)
            {
                return 1.0f;
            }
            const uint32_t sourceExtent = planExtent > 0 ? planExtent : renderExtent;
            return static_cast<float>(screenExtent) / static_cast<float>(sourceExtent);
        }

        /** @brief 画面（スワップチェーン）へ写すときの Viewport。画素の矩形を画面の画素へ広げる。 */
        RHI::Viewport GetActiveOutputViewport() const
        {
            const float scaleX = GetOutputScaleX();
            const float scaleY = GetOutputScaleY();
            if (!CurrentViewport || !CurrentViewport->HasDrawableExtent())
            {
                RHI::Viewport viewport = GetActiveLocalViewport();
                viewport.width *= scaleX;
                viewport.height *= scaleY;
                return viewport;
            }

            RHI::Viewport viewport;
            viewport.x = CurrentViewport->PixelRect.X * scaleX;
            viewport.y = CurrentViewport->PixelRect.Y * scaleY;
            viewport.width = CurrentViewport->PixelRect.Width * scaleX;
            viewport.height = CurrentViewport->PixelRect.Height * scaleY;
            viewport.minDepth = CurrentViewport->PixelRect.MinDepth;
            viewport.maxDepth = CurrentViewport->PixelRect.MaxDepth;
            return viewport;
        }

        /** @brief 画面（スワップチェーン）へ写すときの Scissor。画素の矩形を画面の画素へ広げる。 */
        RHI::ScissorRect GetActiveOutputScissor() const
        {
            const float scaleX = GetOutputScaleX();
            const float scaleY = GetOutputScaleY();
            const auto scaleEdge = [](int32_t edge, float scale)
            {
                return static_cast<int32_t>(static_cast<float>(edge) * scale + 0.5f);
            };
            if (!CurrentViewport || !CurrentViewport->HasDrawableExtent())
            {
                RHI::ScissorRect scissor = GetActiveLocalScissor();
                scissor.right = scaleEdge(scissor.right, scaleX);
                scissor.bottom = scaleEdge(scissor.bottom, scaleY);
                return scissor;
            }

            RHI::ScissorRect scissor;
            scissor.left = scaleEdge(CurrentViewport->Scissor.Left, scaleX);
            scissor.top = scaleEdge(CurrentViewport->Scissor.Top, scaleY);
            scissor.right = scaleEdge(CurrentViewport->Scissor.Right, scaleX);
            scissor.bottom = scaleEdge(CurrentViewport->Scissor.Bottom, scaleY);
            return scissor;
        }

        void EnqueueFrameCommand(const FrameCommand& command)
        {
            if (PendingFrameCommands)
            {
                PendingFrameCommands->push_back(command);
                return;
            }

            if (Renderer && CommandList)
            {
                Container::VariableArray<FrameCommand> immediateCommands;
                immediateCommands.push_back(command);
                Renderer->ExecuteFrameCommands(immediateCommands, CommandList);
            }
        }

        void EnqueueFullscreenPass(RHI::RenderPassPtr renderPass,
                                   RHI::FramebufferPtr framebuffer,
                                   const RHI::Viewport& viewport,
                                   const RHI::ScissorRect& scissor,
                                   RHI::PipelinePtr pipeline,
                                   RHI::DescriptorSetPtr descriptorSet,
                                   uint32_t descriptorSetSlot = 0,
                                   uint32_t vertexCount = 3)
        {
            EnqueueFrameCommand(FrameCommand::CreateFullscreenPass(renderPass,
                                                                   framebuffer,
                                                                   viewport,
                                                                   scissor,
                                                                   pipeline,
                                                                   descriptorSet,
                                                                   descriptorSetSlot,
                                                                   vertexCount));
        }

        void EnqueueTextureBarrier(RHI::TexturePtr texture,
                                   RHI::ResourceState beforeState,
                                   RHI::ResourceState afterState,
                                   uint32_t mipLevel = 0,
                                   uint32_t arrayIndex = 0,
                                   uint32_t mipCount = 0,
                                   uint32_t arrayCount = 0)
        {
            EnqueueFrameCommand(FrameCommand::CreateTextureBarrier(texture,
                                                                  beforeState,
                                                                  afterState,
                                                                  mipLevel,
                                                                  arrayIndex,
                                                                  mipCount,
                                                                  arrayCount));
        }

        /** @brief バッファのバリアを、フレームの記録の順（描画パスの前後）に積む */
        void EnqueueBufferBarrier(RHI::BufferPtr buffer,
                                  RHI::ResourceState beforeState,
                                  RHI::ResourceState afterState)
        {
            EnqueueFrameCommand(FrameCommand::CreateBufferBarrier(buffer, beforeState, afterState));
        }

        /**
         * @brief MegaGeometryPass の記録コマンド（今のビューポートのカメラ・描画範囲・表示・フレームの通し番号）を作る
         *
         * 通常は EnqueueMegaGeometryPass がキューへ積む。ビジビリティバッファの ID のラスタが記録を自分の Execute へ移す経路
         * （MegaGeometryPass::IsFrameRecordDeferred）では、ラスタがこのコマンドを作って記録を呼ぶ。
         */
        FrameCommand BuildMegaGeometryPassCommand(MegaGeometryPass* pass)
        {
            const CameraProxy *activeCamera = GetActiveCamera();
            FrameCommand command = FrameCommand::CreateMegaGeometryPass(pass,
                                                                        Resources.MegaGeometry,
                                                                        activeCamera ? *activeCamera : CameraProxy{},
                                                                        activeCamera != nullptr,
                                                                        GetActiveLocalViewport(),
                                                                        GetActiveLocalScissor(),
                                                                        GetActiveDebugMode());
            command.MegaGeometry.Textures = Resources.Textures;
            command.MegaGeometry.FrameNumber = FrameNumber;
            command.MegaGeometry.TemporalFrameIndex = TemporalFrameIndex;
            command.MegaGeometry.InFlightIndex = FrameIndex;
            command.MegaGeometry.RenderFrameSerial = ResolveRenderFrameSerial();
            command.MegaGeometry.bDeterministicCapture = bDeterministicCapture;
            command.MegaGeometry.bTemporalEpochStart = bTemporalEpochStart;
            command.MegaGeometry.FrameResources = FrameResources;
            if (CurrentViewport)
            {
                command.MegaGeometry.ViewId = CurrentViewport->ViewId;
                command.MegaGeometry.ViewportId = CurrentViewport->ViewportId;
            }
            if (const CameraProxy *previousCamera = GetPreviousCamera())
            {
                command.MegaGeometry.PreviousCamera = *previousCamera;
                command.MegaGeometry.bHasPreviousCamera = true;
            }
            return command;
        }

        void EnqueueMegaGeometryPass(MegaGeometryPass* pass)
        {
            EnqueueFrameCommand(BuildMegaGeometryPassCommand(pass));
        }

        // ========================================
        // 現在のレンダーパスコンテキスト
        // ========================================

        /**
         * @brief 現在アクティブなレンダーパス
         *
         * RenderingCoordinatorが既にBeginRenderPassしている場合、
         * パスはこのレンダーパス内で描画を行います。
         * nullptrの場合、パスが自分でBeginRenderPass/EndRenderPassを呼びます。
         */
        RHI::IRenderPass *CurrentRenderPass = nullptr;

        /**
         * @brief 現在アクティブなフレームバッファ
         *
         * SwapChainフレームバッファへの直接描画時に使用されます。
         */
        RHI::IFramebuffer *CurrentFramebuffer = nullptr;

        /**
         * @brief レンダーパスが外部で管理されているか
         *
         * trueの場合、パスはBeginRenderPass/EndRenderPassを呼びません。
         * RenderingCoordinatorが既にレンダーパスを開始している場合にtrueになります。
         */
        bool bRenderPassActive = false;

        // ========================================
        // overlay seam 専用 presentation load 経路
        // ========================================

        /**
         * @brief overlay seam 用の最終 blit 後 back buffer へ load-blend する load render pass
         *
         * 録画窓内の汎用 CurrentRenderPass/CurrentFramebuffer は overlay seam では
         * clear 系/未 Begin のため流用不可。RenderingCoordinator が seam で経路
         * (bOverlayComposite)に応じ legacy/graph の presentation load 経路を選んで設定する。
         * overlay 0 件のときは未設定(nullptr)のままで完全 no-op。
         */
        RHI::IRenderPass *OverlayLoadRenderPass = nullptr;

        /**
         * @brief OverlayLoadRenderPass に対応する back buffer framebuffer[imageIndex]
         */
        RHI::IFramebuffer *OverlayLoadFramebuffer = nullptr;

        /**
         * @brief overlay が composite 経路で描かれたか(=ShouldCompose 結果)
         *
         * true なら graph(composite) presentation load 経路、false なら legacy 経路で
         * back buffer が残されている。OverlayLoadRenderPass/Framebuffer の選択根拠。
         */
        bool bOverlayComposite = false;

        /**
         * @brief overlay seam で処理中の FramePacket が占有するスロット index
         *
         * RenderThread が RenderFrame で処理中のパケットのスロット index
         * (FramePacketManager::GetSlotIndex)を seam が設定する。overlay パスが
         * FramePacket スロット寿命に束ねた per-slot リソース(オーバーレイのドローデータ
         * スナップショット等)を読む際の添字。GameThread の書込みスロットと RenderThread の
         * 読取スロットはプール排他で同一スロットに対して時間的に重ならないため、本 index で
         * 添字すれば use-after-free なく安全に読める。既定 FRAME_PACKET_BUFFER_COUNT は無効値。
         */
        uint32_t OverlayPacketSlotIndex = 0;

        // ========================================
        // フレーム情報
        // ========================================

        /** @brief 現在のフレームインデックス（ダブル/トリプルバッファリング用） */
        uint32_t FrameIndex = 0;

        /** @brief FramePacketの単調なフレーム番号 */
        uint64_t FrameNumber = 0;

        /**
         * @brief このビューの今のフレームに TAA が実際に掛かるか。
         *
         * SceneView::Render が SetTemporalAAApplied と同じ値を立てる。
         * 切り抜きの Hash はこれが偽なら Test に落ちる。
         */
        bool bTemporalAAApplied = false;

        /**
         * @brief TAA が掛かったフレームのジッタの番号を位相の周期で割った余り。
         *
         * 切り抜きの Hash の位相に使う。TAA が掛からないビューでは 0。
         */
        uint32_t TemporalAAJitterIndex = 0;

        /**
         * @brief RenderThread が記録したフレームごとに 1 ずつ増える通し番号（同じフレームの全ビューポートで同じ値）
         *
         * 1 フレームに同じパスが何回も Execute される（複数のビューポート）ので、UBO・ディスクリプタセットなどの
         * フレームごとの資源は、Execute の回数ではなくこの番号で「次のフレームか」を決める（FrameUseRing）。
         * 0 は未設定で、そのときは FrameNumber + 1 を使う（RenderingCoordinator を通さない手組みの文脈）。
         */
        uint64_t RenderFrameSerial = 0;

        /**
         * @brief GPU の仕事が完了したと確かめられた、最後の RenderFrameSerial（このフレームの記録を始めた時点）
         *
         * 提出の serial が完了済みになったフレームのうち、通し番号が最大のもの。飛行中のフレームの数に依らず、
         * 「その通し番号のフレームが GPU に書かせた読み戻し先は、ホストが読んでよい」を表す。
         * 0 は未設定（RenderingCoordinator を通さない手組みの文脈）で、完了したフレームが無いものとして扱う。
         */
        uint64_t CompletedRenderFrameSerial = 0;

        /**
         * @brief このフレームの持ち主の借りる口（フレームごとに書くデータを借りる先）
         *
         * 直列の記録では持ち主自身（全ビュー・ビューポート・overlay で同じ）を指す。RenderGraph が Parallel の区間を
         * 記録するときは、区間（コマンドリスト）ごとに同じ持ち主の別の口を入れた文脈を写して渡すので、パスは口の
         * 違いを気にせずここから借りればよい（同時に記録するワーカーが 1 つのカーソル・pool を共有しない）。
         * 借りた物は、飛行中のフレームの番号や提出の通し番号を扱わずに、このフレームの間だけ使える。
         * 戻す時期（提出の完了・提出しなかったフレームの次の開始）は持ち主が決める（GetOwner() で引ける）。
         * nullptr は RenderingCoordinator を通さない手組みの文脈。
         */
        FrameResourceLane* FrameResources = nullptr;

        /** @brief FramePacket の環境から詰めた、このフレームの環境 UBO の中身。 */
        GPUEnvironmentParams EnvironmentGpu = MakeDefaultEnvironmentGpuParams();
        /**
         * @brief フレームの持ち主から 1 回だけ借りた環境 UBO。パスは AcquireEnvironmentConstants で引く。
         *
         * Parallel の区間へ文脈を写しても同じ切れ端を使い、同じフレームの間は有効。
         */
        FrameUploadAllocation EnvironmentConstants;

        /** @brief FrameUseRing に渡すフレームの通し番号（未設定なら FrameNumber + 1） */
        uint64_t ResolveRenderFrameSerial() const
        {
            return RenderFrameSerial != 0 ? RenderFrameSerial : FrameNumber + 1;
        }

        /** @brief スクリーン幅 */
        uint32_t ScreenWidth = 0;

        /** @brief スクリーン高さ */
        uint32_t ScreenHeight = 0;

        /** @brief 内部描画幅 */
        uint32_t RenderWidth = 0;

        /** @brief 内部描画高さ */
        uint32_t RenderHeight = 0;

        /** @brief 前フレームからの経過時間（秒） */
        float DeltaTime = 0.0f;

        /** @brief アプリケーション開始からの経過時間（秒） */
        double TotalTime = 0.0;

        /** @brief ゲームの時間。DeltaTime は RenderThread のフレーム時間なので、拡張のパスはこちらを使う。 */
        RenderExtensionFrameInfo ExtensionFrame;

        /** @brief フレームパケットから値で写した、試験だけで使う頂点アニメの正弦の揺れの許可。 */
        bool bVertexAnimationTestDisplacement = false;

        /** @brief フレームパケットから値で写した世界共通の風。 */
        WindParameters Wind = MakeDefaultWindParameters();

        /**
         * @brief 決定的な撮影（--capture-deterministic）のフレームか
         *
         * 真の間、DeltaTime・TotalTime は 1/60 秒の固定刻みで、TemporalFrameIndex がエポックからの番号になる。
         */
        bool bDeterministicCapture = false;

        /** @brief 決定的な撮影のエポックの最初のフレーム。時間的な状態（履歴・乱数の列・順応）を捨てて数え直す */
        bool bTemporalEpochStart = false;

        /** @brief 時間方向に動かす雑音の位相に使うフレーム番号。通常は FrameNumber、決定的な撮影ではエポックからの番号 */
        uint64_t TemporalFrameIndex = 0;
    };

} // namespace NorvesLib::Core::Rendering

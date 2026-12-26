#pragma once

#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Rendering/SkyAtmosphere.h"
#include "Rendering/VolumetricFog.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    enum class FrameCaptureSourceKind : uint8_t
    {
        PresentationColor,
        SceneColor,
        BackBuffer,
        GBufferVelocity,
        RTGIDiffuseIndirect, ///< R6 RTGIのデノイズ後の間接光（検証用）
        RTGIHistoryAge,      ///< R6 RTGIの書き込み済み履歴age（検証用）
        GBufferNormal,       ///< RGBA16F。w にシェーディングモデルの ID と受け手の印（検証用）
        GBufferMaterial,     ///< RGBA8。a に P0（検証用）
        GBufferEmissive      ///< RGBA16F。a に P1（検証用）
    };

    struct FrameCaptureRequest
    {
        FrameCaptureSourceKind SourceKind = FrameCaptureSourceKind::PresentationColor;
        /**
         * @brief メインSceneViewのパストレーサーがこの試料数を累積するまで取得を待つ（0なら待たない）。
         *
         * 条件を満たさないフレームでは要求を保留したまま次のフレームへ回す。
         */
        uint32_t MinimumPathTracingSamples = 0;
        /**
         * @brief 同じフレームのメインSceneViewのシーンの色（ブルーム前の HDR。プリエクスポージャ後の値）も読み出す
         *
         * 結果は CapturedFrame::SceneColor に入る（撮影の HDR の書き出し用。SourceKind が SceneColor のときは使わない）。
         */
        bool bIncludeSceneColor = false;
        /**
         * @brief 同じフレームのメインSceneViewの GBuffer の生の値（アルベド・法線・粗さ・深度）も読み出す
         *
         * GBufferAovPass（--capture-aov で足す。統計が有効な構成だけ）が書いた 2 枚を写し、結果は CapturedFrame::Aov に入る。
         */
        bool bIncludeAov = false;
        /**
         * @brief 同じフレームのメインSceneViewの大気の書き出し（決めた視線の高さフォグと空気遠近）も読み出す
         *
         * AtmosphereProbePass（--atmosphere-dump で足す。統計が有効な構成だけ）が書いた 1 枚と、その評価に使った値を写し、
         * 結果は CapturedFrame::Atmosphere に入る。
         */
        bool bIncludeAtmosphere = false;
        /**
         * @brief 同じフレームのメインSceneViewの雲の書き出し（決めた画素の視線の雲の透過率・散乱光と、その評価に使った値）も読み出す
         *
         * CloudProbePass（--cloud-dump で足す。統計が有効な構成だけ）が書いた 1 枚と、その評価に使った値を写し、
         * 結果は CapturedFrame::Clouds に入る。
         */
        bool bIncludeClouds = false;
    };

    struct FrameCaptureRequestSnapshot
    {
        uint64_t RequestId = 0;
        FrameCaptureSourceKind SourceKind = FrameCaptureSourceKind::PresentationColor;
        uint32_t MinimumPathTracingSamples = 0;
        bool bIncludeSceneColor = false;
        bool bIncludeAov = false;
        bool bIncludeAtmosphere = false;
        bool bIncludeClouds = false;

        bool IsValid() const
        {
            return RequestId != 0;
        }
    };

    enum class FrameCaptureRequestStatus : uint8_t
    {
        Accepted,
        AlreadyPending,
        NotInitialized
    };

    enum class FrameCaptureResultStatus : uint8_t
    {
        Success,
        SourceUnavailable,
        SourceMissingTransferSrc,
        UnsupportedFormat,
        InvalidDimensions,
        ReadbackBufferCreateFailed,
        MapFailed
    };

    /** @brief 撮影の結果の状態をログの照合用の名前にする */
    inline const char* GetFrameCaptureResultStatusName(FrameCaptureResultStatus status)
    {
        switch (status)
        {
        case FrameCaptureResultStatus::Success:
            return "Success";
        case FrameCaptureResultStatus::SourceUnavailable:
            return "SourceUnavailable";
        case FrameCaptureResultStatus::SourceMissingTransferSrc:
            return "SourceMissingTransferSrc";
        case FrameCaptureResultStatus::UnsupportedFormat:
            return "UnsupportedFormat";
        case FrameCaptureResultStatus::InvalidDimensions:
            return "InvalidDimensions";
        case FrameCaptureResultStatus::ReadbackBufferCreateFailed:
            return "ReadbackBufferCreateFailed";
        case FrameCaptureResultStatus::MapFailed:
            return "MapFailed";
        }
        return "Unknown";
    }

    struct FrameCaptureRequestResult
    {
        FrameCaptureRequestStatus Status = FrameCaptureRequestStatus::NotInitialized;
        uint64_t RequestId = 0;

        bool IsAccepted() const
        {
            return Status == FrameCaptureRequestStatus::Accepted;
        }
    };

    struct FrameCaptureSource
    {
        RHI::TexturePtr Texture;
        RHI::ResourceState CurrentState = RHI::ResourceState::ShaderResource;
        RHI::ResourceState RestoreState = RHI::ResourceState::ShaderResource;
        uint64_t FrameNumber = 0;
        /** @brief その画を描いたときの RenderExtensionFrameInfo::GameTotalTime（秒）。 */
        double GameTotalTime = 0.0;
        /** @brief その画を描いたときの RenderExtensionFrameInfo::PreviousRenderedTotalTime（秒）。 */
        double PreviousRenderedTotalTime = 0.0;
        RHI::PresentationColorSpace ColorSpace = RHI::PresentationColorSpace::Unknown;
        RHI::PresentationTransfer Transfer = RHI::PresentationTransfer::Unknown;
        bool bHardwareSrgbEncode = false;
        bool bShaderSrgbEncode = false;
    };

    /**
     * @brief シーンの色を描いたカメラの表示変換の差し替え（撮影の HDR から表示の値を見積もる手掛かり）
     *
     * 前半はカメラの CameraToneMapCurve・CameraGradingOverride を写したもの。差し替えが無いカメラは View の既定の
     * トーンマップ・グレーディングで描かれ、前半には入らない（bGradingOverride が false）。
     * 後半（ToneMap・Vignette・bBloom・bFxaa）は、ポストのパスがそのフレームで実際に使った値。
     */
    struct FrameCaptureDisplayInfo
    {
        /** @brief トーンマップの曲線がカメラの差し替えの NeutralLinear か */
        bool bNeutralLinear = false;
        /** @brief カメラのグレーディングの差し替えが有効か（false ならほかの値は使わない） */
        bool bGradingOverride = false;
        float Contrast = 1.0f;
        float ContrastPivot = 0.18f;
        float Saturation = 1.0f;
        float Temperature = 0.0f;
        float VignetteIntensity = 0.0f;
        float VignetteRadius = 0.8f;
        float VignetteSoftness = 0.5f;
        /** @brief 見た目の 3D LUT が掛かるか（グレーディングの後。ここには LUT の中身を写さない） */
        bool bLookLut = false;
        /** @brief 色収差の画素数（0 で掛けない） */
        float ChromaticAberrationPixels = 0.0f;
        /** @brief レンズダートの強さ（0 ならカメラの指定なし） */
        float LensDirtIntensity = 0.0f;

        /**
         * @brief そのフレームでトーンマップのパスが実際に使った値（tonemapping.frag の定数と同じ意味）
         *
         * カメラの差し替えと View の既定を解いた後の値。bRecorded が false ならパスが走っていない。
         */
        struct ToneMapRecord
        {
            bool bRecorded = false;
            /** @brief tonemapping.frag の operatorType（4: ACES 2.0 SDR LUT、5: NeutralLinear、6: ACES 2.0 HDR LUT など） */
            uint32_t OperatorType = 0;
            bool bBypass = false;
            /** @brief 0: View の設定の式、1: カメラの差し替えの式 */
            uint32_t GradingMode = 0;
            float ColorFilter[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            float Contrast = 1.0f;
            float ContrastPivot = 0.18f;
            float Saturation = 1.0f;
            float Brightness = 0.0f;
            float Temperature = 0.0f;
            float LookLutIntensity = 0.0f;
            /** @brief トーンマップの中のビネット（強さ・半径・幅） */
            float Vignette[3] = {0.0f, 0.8f, 0.5f};
            float FilmGrainStrength = 0.0f;
            /** @brief 入力をシーンの色でなく表示変換の照合の色の階段にしたか */
            bool bDisplayRamp = false;
        };
        ToneMapRecord ToneMap;

        /** @brief そのフレームで VignettePass が実際に使った値（vignette.frag の定数と同じ意味） */
        struct VignetteRecord
        {
            bool bRecorded = false;
            bool bEnabled = false;
            float Intensity = 0.0f;
            float Radius = 0.8f;
            float Softness = 0.5f;
            float ChromaticAberrationPixels = 0.0f;
        };
        VignetteRecord Vignette;

        /** @brief ブルーム（レンズダートを含む）と FXAA のパスが有効だったか */
        bool bBloom = false;
        bool bFxaa = false;
    };

    /**
     * @brief GBuffer の生の値（AOV）を描いたカメラ（撮影の AOV の書き出しが、深度の意味と投影を残すための値）
     *
     * 座標はワールド（m、+Y が上）。向きは単位ベクトル。
     */
    struct FrameCaptureAovCamera
    {
        bool bValid = false;
        float Position[3] = {0.0f, 0.0f, 0.0f};
        float Forward[3] = {0.0f, 0.0f, -1.0f};
        float Up[3] = {0.0f, 1.0f, 0.0f};
        float Right[3] = {1.0f, 0.0f, 0.0f};
        /** @brief 縦の画角[度]と縦横比（幅 / 高さ） */
        float VerticalFieldOfViewDegrees = 60.0f;
        float AspectRatio = 16.0f / 9.0f;
        float NearPlane = 0.1f;
        float FarPlane = 1000.0f;
        bool bOrthographic = false;
        bool bHasCameraRelativeInverseViewProjection = false;
        /**
         * @brief 撮影に使った投影の、カメラの位置を原点にした逆ビュー射影行列。
         * TAA のジッタ・正射影の幅・デバイスの Y の反転・逆 Z を含む。NDC は Vulkan のフレームバッファの向き（行 0 が上）。
         * 広い正射影で描画の逆行列が行列式の閾値により単位行列になる場合は、倍精度で求め直した逆行列を記録する。
         * AOV の書き出しで Ids.a のデバイス深度を戻すために使う。PFM の深度を求めるシェーダーには描画と同じ逆ビュー射影行列を渡す。
         * CameraViewConstants::CopyShaderCameraRelativeInverseViewProjection と同じ GLSL の mat4 の列順。
         * ベクトル v との積は out[r] = Σ_c m[c * 4 + r] * v[c]。
         */
        float CameraRelativeInverseViewProjection[16] = {};
        /**
         * @brief 同じフレームの物の ID の表（ObjectIdExportPass が作り GBufferAovPass が写す）。
         * カメラと同じ道で撮影の記録へ運ぶ。添字は ID - 1、値は物の ObjectId。空なら表が無い。
         */
        Container::VariableArray<uint64_t> ObjectIds;
        /**
         * @brief 撮影の要求を受けた時点の名前。RenderWorld::TryConsumeCapturedFrame が載せる。
         * ObjectIds と同じ並び。名前を引けない物や名前が無い物は空の文字列。ID の表が無ければ配列も空。
         */
        Container::VariableArray<Container::String> ObjectNames;
    };

    /** @brief 大気の書き出し（AtmosphereProbePass）が評価する視線の数の上限（volumetrics_probe.frag の kAtmosphereProbeMaxRays と同じ） */
    inline constexpr uint32_t FrameCaptureAtmosphereMaxRays = 256u;
    /** @brief 大気の書き出しの 1 つの媒質の行の数（行の意味は AtmosphereProbePass と SaveCapturedAtmosphere の約束） */
    inline constexpr uint32_t FrameCaptureAtmosphereProbeRows = 10u;
    /**
     * @brief 大気の書き出しが同じ視線を評価する媒質の数（画像の行は媒質ごとに FrameCaptureAtmosphereProbeRows ずつ並ぶ）
     *
     * 0 番はそのフレームの媒質、1 番は検査用の割り振り（FrameCaptureAtmosphereTestMedia）。
     */
    inline constexpr uint32_t FrameCaptureAtmosphereMediumCount = 2u;
    /** @brief 霧と空気遠近を一緒に積む視線の歩数（Common/VolumetricsCommon.glsl の kAtmosphereSteps と同じ。書き出しに記録する） */
    inline constexpr uint32_t VolumetricsAtmosphereMarchSteps = 32u;

    /** @brief 大気の書き出しの視線の種類 */
    enum class FrameCaptureAtmosphereRayKind : uint8_t
    {
        /** @brief 太陽からの方位差と仰角で決めた向きに、決めた距離まで */
        Direction,
        /** @brief 視点の足元の水平な地表の、決めた水平距離の点まで */
        Ground,
    };

    /** @brief 大気の書き出しの 1 本の視線（向きはワールド、+Y が上） */
    struct FrameCaptureAtmosphereRay
    {
        FrameCaptureAtmosphereRayKind Kind = FrameCaptureAtmosphereRayKind::Direction;
        /** @brief 太陽の方位からの方位差[度]（太陽の方位角と同じ回り方） */
        float AzimuthOffsetDegrees = 0.0f;
        /** @brief 仰角[度]（Ground は地表の点への向きの仰角） */
        float ElevationDegrees = 0.0f;
        /** @brief Direction は視線の距離 m、Ground は地表の点までの水平距離 m */
        float NominalDistanceMeters = 0.0f;
        float Direction[3] = {0.0f, 1.0f, 0.0f};
        /** @brief 評価した視線の長さ m */
        float DistanceMeters = 0.0f;
    };

    /**
     * @brief 大気の書き出しの検査用の媒質: そのフレームの空気遠近の Mie の一部を高さフォグへ移した割り振り
     *
     * 霞を空の大気の Mie そのものとして高さフォグと空気遠近で割り振るシーン（荒野）で、霧の割合が 0 でも霧の式を正解と
     * 比べられるようにする。高さフォグはワールドの y = 0 を基準に、その高度の空気遠近の Mie の消散係数 × FogShare の密度で、
     * 空の Mie と同じ尺度高さで薄くする。空気遠近の Mie の密度の倍率は × (1 − FogShare)。描画には使わない。
     */
    struct FrameCaptureAtmosphereTestMedia
    {
        bool bValid = false;
        float FogShare = 0.0f;
        VolumetricFogParameters Fog;
        AerialPerspectiveParameters Aerial;
        /** @brief 空気遠近の定数（Mie は密度の倍率を掛けた後） */
        float MieExtinction = 0.0f;
        float MieScattering = 0.0f;
    };

    /**
     * @brief 大気の書き出しを評価したフレームの値（AtmosphereProbePass が VolumetricsPass と同じ規則で求めたもの）
     */
    struct FrameCaptureAtmosphereInfo
    {
        bool bValid = false;
        /** @brief 評価の起点（カメラの位置、ワールド m）と、そのフレームのプリエクスポージャ */
        float CameraPosition[3] = {0.0f, 0.0f, 0.0f};
        float PreExposure = 1.0f;
        /** @brief Ground の視線の地表を、カメラからこの高さだけ下の水平面とみなす（m） */
        float GroundEyeHeightMeters = 0.0f;
        /** @brief 空・空気遠近・高さフォグのパラメータ（そのフレームの sanitize 済みの値） */
        SkyAtmosphereParameters Sky;
        AerialPerspectiveParameters Aerial;
        VolumetricFogParameters Fog;
        float FallbackFogColor[3] = {0.0f, 0.0f, 0.0f};
        /** @brief 空気遠近・空の放射輝度 LUT（高さフォグの色）・太陽の単一散乱がそのフレームで使えたか */
        bool bAerialAvailable = false;
        bool bSkyRadianceAvailable = false;
        bool bDirectionalAvailable = false;
        /** @brief 太陽の単一散乱に使った方向光の進む向き（LightProxy の Direction を正規化したもの）・放射輝度・位相の異方性 */
        float DirectionalDirection[3] = {0.0f, 0.0f, 0.0f};
        float DirectionalRadiance[3] = {0.0f, 0.0f, 0.0f};
        float DirectionalAnisotropy = 0.0f;
        /** @brief 空気遠近の定数（VolumetricsPass が詰めた値。Mie は密度の倍率を掛けた後） */
        float RayleighExtinction[3] = {0.0f, 0.0f, 0.0f};
        float MieExtinction = 0.0f;
        float MieScattering = 0.0f;
        float TransmittanceLutObserverV = 0.0f;
        /** @brief 画像の 2 番目の媒質の行を評価した検査用の割り振り */
        FrameCaptureAtmosphereTestMedia TestMedia;
        uint32_t RayCount = 0;
        FrameCaptureAtmosphereRay Rays[FrameCaptureAtmosphereMaxRays];
    };

    /** @brief 雲の書き出し（CloudProbePass）が評価する視線の数の上限（cloud_layer_probe.frag の kCloudProbeMaxRays と同じ） */
    inline constexpr uint32_t FrameCaptureCloudMaxRays = 256u;
    /** @brief 雲の書き出しの行の数（行の意味は CloudProbePass と SaveCapturedClouds の約束） */
    inline constexpr uint32_t FrameCaptureCloudProbeRows = 8u;
    /** @brief cloud_layer.frag の定数（CloudLayerParams。std140）の float の数 */
    inline constexpr uint32_t FrameCaptureCloudShaderParamCount = 68u + 8u * SkyAerialProfileSize;

    /**
     * @brief 雲の書き出しを評価したフレームの値（CloudProbePass が CloudLayerPass と同じ規則で求めたもの）
     *
     * 密度場の 3D ノイズの texel は書き出しが CloudLayerPass と同じ関数（BuildCloudNoiseTexels）で作り直す。
     */
    struct FrameCaptureCloudInfo
    {
        bool bValid = false;
        /** @brief CloudLayerPass と同じ規則で詰めた cloud_layer.frag の定数（CloudLayerParams の std140 の並びのまま） */
        float ShaderParams[FrameCaptureCloudShaderParamCount] = {};
        /** @brief そのフレームの雲の層と空のパラメータ（sanitize 済み） */
        CloudLayerParameters Cloud;
        SkyAtmosphereParameters Sky;
        /** @brief 雲の風のずれを決めた時刻（秒）と、歩の端数の位相に使ったフレームの番号 */
        double TimeSeconds = 0.0;
        uint64_t TemporalFrameIndex = 0;
        /** @brief 雲を描く画面の大きさ（画素。視線の画素の座標の基準） */
        uint32_t TargetWidth = 0;
        uint32_t TargetHeight = 0;
        /** @brief 3D ノイズの一辺の texel の数（基本の形・細部） */
        uint32_t ShapeNoiseSize = 0;
        uint32_t DetailNoiseSize = 0;
        /** @brief 周期の比（細部・天気の模様の周期 = 基本の形の周期 × 比）と、風のずれの規則（CloudLayerPass の定数） */
        float DetailScaleRatio = 0.0f;
        float WeatherScaleRatio = 0.0f;
        float DetailWindRatio = 0.0f;
        float DetailRiseVelocity = 0.0f;
        float WeatherRotationCos = 0.0f;
        float WeatherRotationSin = 0.0f;
        float WeatherHighScale = 0.0f;
        float WeatherHighPhaseU = 0.0f;
        float WeatherHighPhaseW = 0.0f;
        uint32_t RayCount = 0;
        /** @brief 視線の画素の中心（gl_FragCoord と同じ。左上が原点） */
        float RayPixels[FrameCaptureCloudMaxRays][2] = {};
        /** @brief 同じフレーム・同じ定数で全画素の雲の不透明度の画像（TargetWidth × TargetHeight）も書いたか */
        bool bOpacity = false;
    };

    struct FrameCaptureSourceSet
    {
        FrameCaptureSource PresentationColor;
        FrameCaptureSource SceneColor;
        FrameCaptureSource BackBuffer;
        FrameCaptureSource GBufferVelocity;
        FrameCaptureSource RTGIDiffuseIndirect;
        FrameCaptureSource RTGIHistoryAge;
        FrameCaptureSource GBufferNormal;
        FrameCaptureSource GBufferMaterial;
        FrameCaptureSource GBufferEmissive;
        /**
         * @brief GBufferAovPass の出力（RGBA32F）。表面 = アルベド（線形 RGB）+ 粗さ、幾何 = ワールドの法線 + 視線方向の深度 m
         *
         * --capture-aov でパスを足した構成で、そのフレームにパスが書いたときだけ入る。
         */
        FrameCaptureSource AovSurface;
        FrameCaptureSource AovGeometry;
        /** @brief GBufferAovPass の 3 枚目（RGBA32F）。r = 太陽の可視率（照明の影の結果。空の画素は 0） */
        FrameCaptureSource AovLighting;
        /** @brief GBufferAovPass の 4 枚目（RGBA32F）。r = 地形の印（地形 1・ほか 0・空 0・解決が書いていない画素 255） */
        FrameCaptureSource AovIds;
        FrameCaptureAovCamera AovCamera;
        /**
         * @brief AtmosphereProbePass の出力（RGBA32F。横 = 視線、縦 = FrameCaptureAtmosphereProbeRows の値の種類）
         *
         * --atmosphere-dump でパスを足した構成で、そのフレームにパスが書いたときだけ入る。
         */
        FrameCaptureSource AtmosphereProbe;
        FrameCaptureAtmosphereInfo AtmosphereInfo;
        /**
         * @brief CloudProbePass の出力（RGBA32F。横 = 視線、縦 = FrameCaptureCloudProbeRows の値の種類）
         *
         * --cloud-dump でパスを足した構成で、そのフレームにパスが書いたときだけ入る。
         */
        FrameCaptureSource CloudProbe;
        FrameCaptureCloudInfo CloudInfo;
        /**
         * @brief CloudProbePass の全画素の雲の不透明度の画像（RGBA32F。雲を描く画面と同じ大きさ。チャンネルは cloud_layer_opacity.frag）
         *
         * --wasteland-cloud-opacity でパスに足した構成で、そのフレームに書いたとき（CloudInfo.bOpacity）だけ入る。
         */
        FrameCaptureSource CloudOpacity;
        /** @brief このフレームにメインSceneViewのパストレーサーが累積した試料数（ラスタなら0） */
        uint32_t PathTracingSampleCount = 0;
        /** @brief SceneColor に掛かっているプリエクスポージャ（割ると放射輝度 cd/m²。0 は不明） */
        float SceneColorPreExposure = 0.0f;
        /** @brief SceneColor を描いたカメラの表示変換の差し替え */
        FrameCaptureDisplayInfo SceneColorDisplay;

        const FrameCaptureSource* Find(FrameCaptureSourceKind kind) const
        {
            switch (kind)
            {
            case FrameCaptureSourceKind::PresentationColor:
                return &PresentationColor;
            case FrameCaptureSourceKind::SceneColor:
                return &SceneColor;
            case FrameCaptureSourceKind::BackBuffer:
                return &BackBuffer;
            case FrameCaptureSourceKind::GBufferVelocity:
                return &GBufferVelocity;
            case FrameCaptureSourceKind::RTGIDiffuseIndirect:
                return &RTGIDiffuseIndirect;
            case FrameCaptureSourceKind::RTGIHistoryAge:
                return &RTGIHistoryAge;
            case FrameCaptureSourceKind::GBufferNormal:
                return &GBufferNormal;
            case FrameCaptureSourceKind::GBufferMaterial:
                return &GBufferMaterial;
            case FrameCaptureSourceKind::GBufferEmissive:
                return &GBufferEmissive;
            default:
                return nullptr;
            }
        }

        void Reset()
        {
            PresentationColor = FrameCaptureSource{};
            SceneColor = FrameCaptureSource{};
            BackBuffer = FrameCaptureSource{};
            GBufferVelocity = FrameCaptureSource{};
            RTGIDiffuseIndirect = FrameCaptureSource{};
            RTGIHistoryAge = FrameCaptureSource{};
            GBufferNormal = FrameCaptureSource{};
            GBufferMaterial = FrameCaptureSource{};
            GBufferEmissive = FrameCaptureSource{};
            AovSurface = FrameCaptureSource{};
            AovGeometry = FrameCaptureSource{};
            AovLighting = FrameCaptureSource{};
            AovIds = FrameCaptureSource{};
            AovCamera = FrameCaptureAovCamera{};
            AtmosphereProbe = FrameCaptureSource{};
            AtmosphereInfo = FrameCaptureAtmosphereInfo{};
            CloudProbe = FrameCaptureSource{};
            CloudInfo = FrameCaptureCloudInfo{};
            CloudOpacity = FrameCaptureSource{};
            PathTracingSampleCount = 0;
            SceneColorPreExposure = 0.0f;
            SceneColorDisplay = FrameCaptureDisplayInfo{};
        }
    };

    /** @brief FrameCaptureRequest::bIncludeSceneColor で同じフレームから読み出したシーンの色 */
    struct CapturedSceneColor
    {
        /** @brief 読み出せたか（要求していない・失敗したときは false で、ほかの値は空） */
        bool bValid = false;
        uint32_t Width = 0;
        uint32_t Height = 0;
        RHI::Format Format = RHI::Format::UNKNOWN;
        uint32_t BytesPerPixel = 0;
        uint32_t RowPitchBytes = 0;
        /** @brief 画素に掛かっているプリエクスポージャ（割ると放射輝度 cd/m²） */
        float PreExposure = 0.0f;
        /** @brief 画素を描いたカメラの表示変換の差し替え */
        FrameCaptureDisplayInfo Display;
        Container::VariableArray<uint8_t> Pixels;
    };

    /** @brief 読み出した 1 枚の画素（行は上から、RowPitchBytes ごと） */
    struct CapturedImage
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        RHI::Format Format = RHI::Format::UNKNOWN;
        uint32_t BytesPerPixel = 0;
        uint32_t RowPitchBytes = 0;
        Container::VariableArray<uint8_t> Pixels;
    };

    /** @brief FrameCaptureRequest::bIncludeAov で同じフレームから読み出した GBuffer の生の値 */
    struct CapturedAov
    {
        /** @brief 読み出せたか（要求していない・失敗したときは false で、ほかの値は空） */
        bool bValid = false;
        /** @brief RGBA32F。rgb = アルベド（線形）、a = 粗さ。空の画素は rgb = 0・a = 0 */
        CapturedImage Surface;
        /**
         * @brief RGBA32F。xyz = ワールドの法線（GBuffer の値のまま）、w = PFM の視線方向の深度 m。空の画素は xyz = 0・w = +∞。
         * w は描画と同じ逆ビュー射影行列で求める従来の値。AOV の深度の書き出しは Ids.a を使う。
         */
        CapturedImage Geometry;
        /**
         * @brief RGBA32F。r = 太陽の可視率（0〜1。影の地図・RT 影と接触影の結果で、n·l は掛けない）。空の画素は 0。
         * g = RTGI の遮蔽の診断の時間の蓄積の後の出力の a（2 × 符号 + 空の分）、b = 空間のフィルタの後の空の分（RTGI が無ければ -1）
         */
        CapturedImage Lighting;
        /**
         * @brief RGBA32F。r = 画素の三角形が地形の面の材質なら 1、ほかの物なら 0（可視バッファの解決が面の法線と同じフレームに書いた値）。
         * r は空の画素なら 0、このフレームに解決が書いていない物の画素なら 255。
         * g = 物の ID（1〜16777215 の正確な整数を浮動小数で記録。物が無いか書かなかったときは 0）。
         * b = 物の画素は 1、空は 0。
         * a = 物の画素のデバイス深度（AOV の書き出しが Camera.CameraRelativeInverseViewProjection で戻す）。
         * 空の画素は r・g・b・a とも 0。
         */
        CapturedImage Ids;
        FrameCaptureAovCamera Camera;
    };

    /** @brief FrameCaptureRequest::bIncludeAtmosphere で同じフレームから読み出した大気の書き出し */
    struct CapturedAtmosphere
    {
        /** @brief 読み出せたか（要求していない・失敗したときは false で、ほかの値は空） */
        bool bValid = false;
        /** @brief RGBA32F。横 = 視線（Info.Rays の順）、縦 = 値の種類 */
        CapturedImage Probe;
        FrameCaptureAtmosphereInfo Info;
    };

    /** @brief FrameCaptureRequest::bIncludeClouds で同じフレームから読み出した雲の書き出し */
    struct CapturedClouds
    {
        /** @brief 読み出せたか（要求していない・失敗したときは false で、ほかの値は空） */
        bool bValid = false;
        /** @brief RGBA32F。横 = 視線（Info.RayPixels の順）、縦 = 値の種類 */
        CapturedImage Probe;
        FrameCaptureCloudInfo Info;
        /** @brief 全画素の雲の不透明度の画像を読み出せたか（Info.bOpacity のフレームだけ） */
        bool bOpacityValid = false;
        /** @brief RGBA32F。行は上から（gl_FragCoord と同じ向き）。チャンネルは cloud_layer_opacity.frag の約束 */
        CapturedImage Opacity;
    };

    struct CapturedFrame
    {
        FrameCaptureResultStatus Status = FrameCaptureResultStatus::SourceUnavailable;
        FrameCaptureSourceKind SourceKind = FrameCaptureSourceKind::PresentationColor;
        uint64_t RequestId = 0;
        uint64_t FrameNumber = 0;
        /** @brief その画を描いたときの RenderExtensionFrameInfo::GameTotalTime（秒）。 */
        double GameTotalTime = 0.0;
        /** @brief その画を描いたときの RenderExtensionFrameInfo::PreviousRenderedTotalTime（秒）。 */
        double PreviousRenderedTotalTime = 0.0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        RHI::Format Format = RHI::Format::UNKNOWN;
        uint32_t BytesPerPixel = 0;
        uint32_t RowPitchBytes = 0;
        RHI::PresentationColorSpace ColorSpace = RHI::PresentationColorSpace::Unknown;
        RHI::PresentationTransfer Transfer = RHI::PresentationTransfer::Unknown;
        bool bHardwareSrgbEncode = false;
        bool bShaderSrgbEncode = false;
        /** @brief 取得したフレームでパストレーサーが累積していた試料数（ラスタなら0） */
        uint32_t PathTracingSampleCount = 0;
        Container::VariableArray<uint8_t> Pixels;
        /** @brief 要求したときだけ入る、同じフレームのシーンの色（ブルーム前の HDR） */
        CapturedSceneColor SceneColor;
        /** @brief 要求したときだけ入る、同じフレームの GBuffer の生の値 */
        CapturedAov Aov;
        /** @brief 要求したときだけ入る、同じフレームの大気の書き出し */
        CapturedAtmosphere Atmosphere;
        /** @brief 要求したときだけ入る、同じフレームの雲の書き出し */
        CapturedClouds Clouds;

        bool IsSuccess() const
        {
            return Status == FrameCaptureResultStatus::Success;
        }
    };

} // namespace NorvesLib::Core::Rendering

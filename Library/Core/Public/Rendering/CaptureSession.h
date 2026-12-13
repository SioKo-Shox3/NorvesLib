// 撮影セッションの JSON からフレームごとの撮影計画を作り、実行結果を manifest に書き出す。
#pragma once

#include "Container/Span.h"
#include "Rendering/AovExport.h"

namespace NorvesLib::Core::Rendering
{
    /** @brief 撮影セッションの passes に指定できる画像の種類。 */
    enum class CaptureSessionPass : uint8_t
    {
        Color,
        DepthZ,
        DepthDistance,
        NormalView,
        Mask,
        ObjectId
    };

    /** @brief カメラ経路で位置と注視点をつなぐ方法。 */
    enum class CaptureSessionInterpolation : uint8_t
    {
        Linear,
        CatmullRom
    };

    /**
     * @brief カメラ経路の 1 フレームの姿勢と光学設定。
     *
     * 回転キーは Cinematic の TimelineCameraShot と同じ [x, y, z, w]。
     * 正規化した四元数でローカル +Z と +Y を回し、Forward と画面の上方向 Up を得る。
     * 姿勢は正規直交基底で持つ。Right = cross(Forward, Up) は FreeFlyCameraController と同じ向き。
     * Forward が +Z、Up が +Y のとき、Right は −X。ビュー行列は Forward と Up から作る。
     */
    struct CaptureSessionPose
    {
        float Position[3]{};
        float Target[3]{};
        float Forward[3]{0.0f, 0.0f, 1.0f};
        float Up[3]{0.0f, 1.0f, 0.0f};
        float Right[3]{-1.0f, 0.0f, 0.0f};
        float FieldOfViewDegrees = 0.0f;
        float NearPlane = 0.0f;
        float FarPlane = 0.0f;
        bool bHasAperture = false;
        float Aperture = 0.0f;
        bool bHasFocus = false;
        float FocusDistance = 0.0f;
    };

    /** @brief 名前付き視点または経路で指定する 1 フレーム。経路の ViewName は空。 */
    struct CaptureSessionFrame
    {
        uint32_t Frame = 0;
        Container::String ViewName;
        bool bHasPose = false;
        CaptureSessionPose Pose;
    };

    /** @brief 撮影の設定と、撮影順に展開した pass・フレームの列。 */
    struct CaptureSessionPlan
    {
        Container::String OutputDirectory;
        uint32_t Width = 0;
        uint32_t Height = 0;
        Container::VariableArray<CaptureSessionPass> Passes;
        AovDepthPngMapping DepthMapping = AovExportOptions{}.DepthPngMapping;
        float DepthNearMeters = AovExportOptions{}.DepthNearMeters;
        float DepthFarMeters = AovExportOptions{}.DepthFarMeters;
        bool bHasExposureEv100 = false;
        float ExposureEv100 = 0.0f;
        /** @brief 0 は未指定。 */
        uint32_t MinimumPathTracingSamples = 0;
        uint64_t SettleRenderedFrames = 60;
        uint64_t ViewSettleRenderedFrames = 120;
        bool bCameraPath = false;
        float Fps = 0.0f;
        CaptureSessionInterpolation Interpolation = CaptureSessionInterpolation::Linear;
        Container::VariableArray<CaptureSessionFrame> Frames;
    };

    /** @brief UTF-8 の JSON を検査して計画にする。失敗時は outError を設定し、outPlan を変更しない。 */
    bool ParseCaptureSessionJson(Container::Span<const uint8_t> utf8, CaptureSessionPlan& outPlan,
                                 Container::String& outError);

    /** @brief UTF-8 のセッションファイルを読み、検査して計画にする。失敗時は outPlan を変更しない。 */
    bool LoadCaptureSessionFile(const Container::String& path, CaptureSessionPlan& outPlan,
                                Container::String& outError);

    /** @brief 計画に指定した pass が含まれるかを返す。 */
    bool HasCaptureSessionPass(const CaptureSessionPlan& plan, CaptureSessionPass pass);

    /** @brief pass の JSON 名を返す。 */
    const char* GetCaptureSessionPassName(CaptureSessionPass pass);

    /** @brief 計画の AOV の種類と深度 PNG の写像を、書き出しの設定に移す。 */
    AovExportOptions MakeCaptureSessionAovExportOptions(const CaptureSessionPlan& plan);

    /** @brief フレーム番号を 4 桁以上のゼロ埋めの名前にする。 */
    Container::String FormatCaptureSessionFrameStem(uint32_t frame);

    /** @brief 出力先からの相対ファイル名と EXR チャンネル名を記録する。チャンネルが無ければ空。 */
    struct CaptureSessionFileRecord
    {
        Container::String Pass;
        Container::String File;
        Container::String Channel;
    };

    /** @brief 実際に撮影したフレームのカメラと出力を記録する。ラスタ撮影のサンプル数は 0。 */
    struct CaptureSessionFrameRecord
    {
        uint32_t Frame = 0;
        Container::String Stem;
        Container::String ViewName;
        float Position[3]{};
        float Forward[3]{};
        float Up[3]{};
        float Right[3]{};
        float FieldOfViewDegrees = 0.0f;
        float AspectRatio = 0.0f;
        float NearPlane = 0.0f;
        float FarPlane = 0.0f;
        float Aperture = 0.0f;
        float FocusDistance = 0.0f;
        float EV100 = 0.0f;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t PathTracingSamples = 0;
        Container::VariableArray<CaptureSessionFileRecord> Files;
        /** @brief object_id を撮影したフレームで true。 */
        bool bHasObjectTable = false;
        /** @brief 撮影の記録から写した ObjectId。ObjectIds[i] は画像内の ID i + 1 に対応する。 */
        Container::VariableArray<uint64_t> ObjectIds;
        /** @brief ObjectIds と同じ順の Entity の名前。名前が引けなければ空。 */
        Container::VariableArray<Container::String> ObjectNames;
    };

    /** @brief 撮影の起動引数とレンダラーの情報。デバッグ出力の指定が無ければ空。 */
    struct CaptureSessionManifestInfo
    {
        Container::String SceneId;
        Container::String SessionPath;
        Container::VariableArray<Container::String> Arguments;
        Container::String Renderer;
        Container::String PathTracingDebugOutput;
    };

    /** @brief 撮影の設定と実行結果を manifest JSON にまとめて原子的に書く。 */
    bool WriteCaptureSessionManifest(const Container::String& path, const CaptureSessionPlan& plan,
                                     const CaptureSessionManifestInfo& info,
                                     const Container::VariableArray<CaptureSessionFrameRecord>& frames,
                                     Container::String& outError);

} // namespace NorvesLib::Core::Rendering

// FramePacketの前後値だけで薄レンズとシャッターの試料を構築する。
#pragma once

#include "Rendering/SceneProxy.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /** @brief カメラの撮像面の高さ（既定 24 mm）を使うPTカメラの決定論的な1試料。 */
    struct PathTracingCameraSample
    {
        CameraProxy Camera;
        float LensOffset[3] = {};
        float ShutterTime = 1.0f;
        bool bThinLens = false;
    };

    /**
     * @brief 連番の1フレームを描くときの光学系とシャッター区間の固定値
     *
     * 有効なとき、シャッター区間の基準の長さは実時間のDeltaTimeではなくFrameDurationにし、
     * カメラの絞り・ピント距離・シャッター時間をここの値で置き換える（露出は変えない）。
     * 負の値の項目はカメラの値をそのまま使う。
     */
    struct PathTracingSequenceFrameSettings
    {
        bool bEnabled = false;
        /** @brief シャッター区間の基準の長さ（秒）。前後の変換の間隔にあたる。 */
        float FrameDuration = 1.0f / 24.0f;
        /** @brief シャッター時間（秒）。0は動きぼけなし。負ならカメラの値（シャッター角が正ならそれ）を使う。 */
        float ShutterDuration = 1.0f / 48.0f;
        /** @brief 絞りのf値。負ならカメラのAperture。 */
        float Aperture = -1.0f;
        /** @brief ピント距離（m）。0はピンホール。負ならカメラのFocusDistance。 */
        float FocusDistance = -1.0f;
    };

    /** @brief 連番の設定が有限で、フレーム長が正か */
    inline bool IsValidPathTracingSequenceFrameSettings(
        const PathTracingSequenceFrameSettings& settings)
    {
        return std::isfinite(settings.FrameDuration) && settings.FrameDuration > 0.0f &&
               std::isfinite(settings.ShutterDuration) &&
               std::isfinite(settings.Aperture) && settings.Aperture != 0.0f &&
               std::isfinite(settings.FocusDistance);
    }

    /** @brief 連番の設定の絞り・ピント距離・シャッター時間をカメラへ当てる。 */
    inline CameraProxy ApplyPathTracingSequenceOptics(
        const CameraProxy& camera, const PathTracingSequenceFrameSettings& settings)
    {
        CameraProxy result = camera;
        if (!settings.bEnabled)
        {
            return result;
        }
        if (settings.Aperture > 0.0f)
        {
            result.Aperture = settings.Aperture;
        }
        if (settings.FocusDistance >= 0.0f)
        {
            result.FocusDistance = settings.FocusDistance;
        }
        if (settings.ShutterDuration >= 0.0f)
        {
            result.ShutterSpeed = settings.ShutterDuration;
            result.Cinematic.Shutter.ShutterAngleDegrees = 0.0f;
        }
        return result;
    }

    namespace PathTracingCameraDetail
    {
        constexpr float SensorHeight = 0.024f;
        constexpr float Pi = 3.14159265358979323846f;

        inline float Halton(uint32_t index, uint32_t base)
        {
            float result = 0.0f;
            float scale = 1.0f / static_cast<float>(base);
            while (index > 0u)
            {
                result += scale * static_cast<float>(index % base);
                index /= base;
                scale /= static_cast<float>(base);
            }
            return result;
        }

        inline bool Normalize(float vector[3])
        {
            const float lengthSquared = vector[0] * vector[0] +
                                        vector[1] * vector[1] +
                                        vector[2] * vector[2];
            if (!std::isfinite(lengthSquared) || lengthSquared < 1.0e-12f)
            {
                return false;
            }
            const float inverseLength = 1.0f / std::sqrt(lengthSquared);
            for (uint32_t axis = 0u; axis < 3u; ++axis)
            {
                vector[axis] *= inverseLength;
            }
            return true;
        }

        inline float FocalLength(float fieldOfViewDegrees, float sensorHeightMeters)
        {
            if (!std::isfinite(sensorHeightMeters) || sensorHeightMeters <= 0.0f ||
                !std::isfinite(fieldOfViewDegrees) ||
                fieldOfViewDegrees <= 0.0f || fieldOfViewDegrees >= 179.0f)
            {
                return 0.0f;
            }
            return sensorHeightMeters /
                   (2.0f * std::tan(fieldOfViewDegrees * Pi / 360.0f));
        }

        inline float FocalLength(float fieldOfViewDegrees)
        {
            return FocalLength(fieldOfViewDegrees, SensorHeight);
        }
    }

    static_assert(24.0f / 1000.0f == PathTracingCameraDetail::SensorHeight);

    /** @brief 画像の縦に写る撮像面の高さを m で返す。無効な値は既定の 24 mm を使う。 */
    inline float CameraSensorHeightMeters(const CameraProxy& camera)
    {
        const float heightMm = camera.Cinematic.Lens.SensorHeightMm;
        return std::isfinite(heightMm) && heightMm > 0.0f
                   ? heightMm / 1000.0f
                   : PathTracingCameraDetail::SensorHeight;
    }

    /** @brief ピント距離が焦点距離を超える薄レンズの像面倍率。ピント呼吸が無効なら 1。 */
    inline float ComputeFocusBreathingScale(const CameraProxy& camera, float focalLength)
    {
        return camera.Cinematic.Lens.bFocusBreathing ? 1.0f - focalLength / camera.FocusDistance : 1.0f;
    }

    /**
     * @brief 物理レンズの垂直画角を描画の縦横比で確定する。
     *
     * 確定後の SensorHeightMm は画像の縦に写る撮像面の高さ。以後はこの高さをそのまま使うため、
     * 確定済みのカメラに繰り返し適用しても同じ結果になる。
     */
    inline void ResolveCameraLens(CameraProxy& camera, float aspect)
    {
        auto& lens = camera.Cinematic.Lens;
        if (camera.Projection != ProjectionType::Perspective ||
            !std::isfinite(lens.FocalLengthMm) || lens.FocalLengthMm <= 0.0f ||
            !std::isfinite(lens.SensorWidthMm) || lens.SensorWidthMm <= 0.0f ||
            !std::isfinite(lens.SensorHeightMm) || lens.SensorHeightMm <= 0.0f)
        {
            return;
        }

        float filmHeightMm = lens.SensorHeightMm;
        if (lens.GateFit != CameraGateFit::Vertical && std::isfinite(aspect) && aspect > 0.0f)
        {
            const float horizontalFitHeight = lens.SensorWidthMm / aspect;
            filmHeightMm = lens.GateFit == CameraGateFit::Horizontal
                               ? horizontalFitHeight
                               : std::min(filmHeightMm, horizontalFitHeight);
        }
        const float fieldOfView = static_cast<float>(
            std::atan(filmHeightMm / (2.0 * lens.FocalLengthMm)) * (360.0 / PathTracingCameraDetail::Pi));
        if (!std::isfinite(fieldOfView) || fieldOfView <= 0.0f || fieldOfView >= 179.0f)
        {
            return;
        }
        camera.FieldOfView = fieldOfView;
        lens.SensorHeightMm = filmHeightMm;
        lens.GateFit = CameraGateFit::Vertical;
    }

    /** @brief 動きぼけのシャッター時間（秒）を返す。角度 0 は従来の ShutterSpeed を使う。露出には使わない。 */
    inline float ResolveShutterSeconds(const CameraProxy& camera, float frameDuration)
    {
        const auto& shutter = camera.Cinematic.Shutter;
        if (!std::isfinite(shutter.ShutterAngleDegrees) || shutter.ShutterAngleDegrees <= 0.0f)
        {
            return camera.ShutterSpeed;
        }
        const float period = std::isfinite(shutter.VirtualFrameRate) && shutter.VirtualFrameRate > 0.0f
                                 ? 1.0f / shutter.VirtualFrameRate
                                 : frameDuration;
        if (!std::isfinite(period) || period <= 0.0f)
        {
            return 0.0f;
        }
        return std::min(shutter.ShutterAngleDegrees, 360.0f) / 360.0f * period;
    }

    /**
     * @brief 単位円板の極座標標本（半径 0〜1、位相）を、外接円の半径が 1 の正 N 角形へ面積一様に写す。
     *
     * 頂点の位相は回転角 + k·2π/N。扇形の中心からの角 θ は tan(θ) が一様になるように選び、
     * 半径 r を r·cos(π/N) / cos(θ) に写す。これにより円周は各辺に写り、各三角形内の面積密度は一定になる。
     * 羽根が 3 枚未満なら半径と位相をそのまま返す。回転角が有限でなければ 0 として扱う。
     * ラスタの被写界深度シェーダーも同じ写像を使う。
     */
    inline void MapApertureSampleToBlades(uint32_t bladeCount, float bladeRotationRad, float& radius, float& phase)
    {
        if (bladeCount < 3u)
        {
            return;
        }
        const float rotation = std::isfinite(bladeRotationRad) ? bladeRotationRad : 0.0f;
        const float n = static_cast<float>(bladeCount);
        const float sector = 2.0f * PathTracingCameraDetail::Pi / n;
        float local = std::fmod(phase - rotation, sector);
        if (local < 0.0f)
        {
            local += sector;
        }
        const float u = local / sector;
        const float halfAngle = PathTracingCameraDetail::Pi / n;
        const float theta = std::atan(std::tan(halfAngle) * (2.0f * u - 1.0f));
        phase = phase - local + 0.5f * sector + theta;
        radius = radius * std::cos(halfAngle) / std::cos(theta);
    }

    inline PathTracingCameraSample SamplePathTracingCamera(
        const CameraProxy& current, const CameraProxy* previous,
        float frameDeltaTime, uint32_t sampleIndex)
    {
        PathTracingCameraSample result;
        result.Camera = current;
        const uint32_t sequenceIndex = sampleIndex + 1u;
        const float shutterSeconds = ResolveShutterSeconds(current, frameDeltaTime);
        if (std::isfinite(frameDeltaTime) && frameDeltaTime > 0.0f &&
            std::isfinite(shutterSeconds) && shutterSeconds > 0.0f)
        {
            const float shutterFraction =
                std::clamp(shutterSeconds / frameDeltaTime, 0.0f, 1.0f);
            result.ShutterTime = 1.0f - shutterFraction *
                (1.0f - PathTracingCameraDetail::Halton(sequenceIndex, 5u));
        }
        // カットをまたぐ場合や別のカメラに切り替わった場合は、シャッター区間を補間しない。
        if (previous && previous->CameraId == current.CameraId &&
            previous->Projection == current.Projection &&
            previous->SourceCameraId == current.SourceCameraId && previous->CutSerial == current.CutSerial)
        {
            const float previousPosition[3] = {
                previous->PositionX, previous->PositionY, previous->PositionZ};
            float* position[3] = {
                &result.Camera.PositionX, &result.Camera.PositionY,
                &result.Camera.PositionZ};
            for (uint32_t axis = 0u; axis < 3u; ++axis)
            {
                *position[axis] = std::lerp(previousPosition[axis],
                                            *position[axis], result.ShutterTime);
            }
            float forward[3] = {
                std::lerp(previous->ForwardX, current.ForwardX, result.ShutterTime),
                std::lerp(previous->ForwardY, current.ForwardY, result.ShutterTime),
                std::lerp(previous->ForwardZ, current.ForwardZ, result.ShutterTime)};
            float up[3] = {
                std::lerp(previous->UpX, current.UpX, result.ShutterTime),
                std::lerp(previous->UpY, current.UpY, result.ShutterTime),
                std::lerp(previous->UpZ, current.UpZ, result.ShutterTime)};
            if (PathTracingCameraDetail::Normalize(forward) &&
                PathTracingCameraDetail::Normalize(up))
            {
                result.Camera.ForwardX = forward[0];
                result.Camera.ForwardY = forward[1];
                result.Camera.ForwardZ = forward[2];
                result.Camera.UpX = up[0];
                result.Camera.UpY = up[1];
                result.Camera.UpZ = up[2];
            }
            result.Camera.FieldOfView = std::lerp(previous->FieldOfView,
                                                   current.FieldOfView,
                                                   result.ShutterTime);
        }

        const float focalLength = PathTracingCameraDetail::FocalLength(
            result.Camera.FieldOfView, CameraSensorHeightMeters(current));
        if (result.Camera.Projection != ProjectionType::Perspective ||
            !std::isfinite(current.FocusDistance) ||
            current.FocusDistance <= focalLength || focalLength <= 0.0f ||
            !std::isfinite(current.FarPlane) || current.FarPlane <= 0.0f ||
            !std::isfinite(current.Aperture) || current.Aperture <= 0.0f)
        {
            return result;
        }
        float forward[3] = {result.Camera.ForwardX, result.Camera.ForwardY,
                            result.Camera.ForwardZ};
        float up[3] = {result.Camera.UpX, result.Camera.UpY,
                       result.Camera.UpZ};
        if (!PathTracingCameraDetail::Normalize(forward) ||
            !PathTracingCameraDetail::Normalize(up))
        {
            return result;
        }
        float right[3] = {
            forward[1] * up[2] - forward[2] * up[1],
            forward[2] * up[0] - forward[0] * up[2],
            forward[0] * up[1] - forward[1] * up[0]};
        if (!PathTracingCameraDetail::Normalize(right))
        {
            return result;
        }
        up[0] = right[1] * forward[2] - right[2] * forward[1];
        up[1] = right[2] * forward[0] - right[0] * forward[2];
        up[2] = right[0] * forward[1] - right[1] * forward[0];
        const float lensRadius = focalLength / (2.0f * current.Aperture);
        float unitRadius = std::sqrt(PathTracingCameraDetail::Halton(sequenceIndex, 2u));
        float phase = 2.0f * PathTracingCameraDetail::Pi *
            PathTracingCameraDetail::Halton(sequenceIndex, 3u);
        MapApertureSampleToBlades(current.Cinematic.Bokeh.BladeCount, current.Cinematic.Bokeh.BladeRotationRad,
                                  unitRadius, phase);
        const float radius = lensRadius * unitRadius;
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            result.LensOffset[axis] = radius *
                (std::cos(phase) * right[axis] + std::sin(phase) * up[axis]);
        }
        result.bThinLens = true;
        return result;
    }

    /** @brief CoC の直径を画素単位で求める。ピント呼吸が無効なら分母は被写体距離とピント距離の積になる。 */
    inline float ComputePathTracingCocPixels(const CameraProxy& camera,
                                              float objectDistance,
                                              uint32_t imageHeight)
    {
        const float sensorHeight = CameraSensorHeightMeters(camera);
        const float focalLength = PathTracingCameraDetail::FocalLength(camera.FieldOfView, sensorHeight);
        if (imageHeight == 0u || focalLength <= 0.0f ||
            !std::isfinite(camera.FocusDistance) ||
            camera.FocusDistance <= focalLength ||
            !std::isfinite(objectDistance) || objectDistance <= focalLength ||
            !std::isfinite(camera.Aperture) || camera.Aperture <= 0.0f)
        {
            return 0.0f;
        }
        const float diameter = focalLength / camera.Aperture;
        const float focusDenominator = camera.Cinematic.Lens.bFocusBreathing
            ? camera.FocusDistance - focalLength : camera.FocusDistance;
        return diameter * focalLength *
               std::abs(objectDistance - camera.FocusDistance) /
               (objectDistance * focusDenominator) *
               static_cast<float>(imageHeight) / sensorHeight;
    }

    /** @brief 線形部分が一致する並進だけを補間し、回転・scale・shear変化を拒否する。 */
    inline bool InterpolatePathTracingTransform(const float previous[12],
                                                 const float current[12],
                                                 float shutterTime,
                                                 float output[12])
    {
        if (!previous || !current || !output ||
            !std::isfinite(shutterTime) || shutterTime < 0.0f ||
            shutterTime > 1.0f)
        {
            return false;
        }
        for (uint32_t index = 0u; index < 12u; ++index)
        {
            if (!std::isfinite(previous[index]) ||
                !std::isfinite(current[index]))
            {
                return false;
            }
            if (index % 4u != 3u &&
                std::abs(previous[index] - current[index]) > 1.0e-5f)
            {
                return false;
            }
            output[index] = index % 4u == 3u
                                ? std::lerp(previous[index], current[index],
                                            shutterTime)
                                : current[index];
        }
        return true;
    }
}

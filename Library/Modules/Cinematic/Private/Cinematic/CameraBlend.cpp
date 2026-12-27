// 姿勢・レンズ・露出をそれぞれの物理量に合わせて補間する。
#include "Cinematic/CameraBlend.h"

#include "Component/CameraComponent.h"
#include "Math/QuaternionUtils.h"
#include <cmath>
#include <numbers>

namespace NorvesLib::Modules::Cinematic
{
    using Core::Rendering::CameraProxy;

    namespace
    {
        bool IsPositiveFinite(float value)
        {
            return value > 0.0f && std::isfinite(value);
        }

        // 離散選択した値が非有限なら反対側を使い、両方とも非有限のときだけ既定値を使う。
        float SelectFinite(float a, float b, float w, float defaultValue)
        {
            const float selected = w < 0.5f ? a : b;
            const float other = w < 0.5f ? b : a;
            if (std::isfinite(selected))
            {
                return selected;
            }
            return std::isfinite(other) ? other : defaultValue;
        }

        bool CanNormalize(const Math::Vector3& axis)
        {
            const float squared = Math::VectorUtils::LengthSquared(axis);
            return std::isfinite(squared) && squared > Math::Constants::EPSILON * Math::Constants::EPSILON;
        }

        bool TryGetOrientation(const Math::Vector3& forward, const Math::Vector3& up, Math::Quaternion& orientation)
        {
            if (!CanNormalize(forward) || !CanNormalize(up))
            {
                return false;
            }
            const auto f = Math::VectorUtils::Normalize(forward);
            const auto u = Math::VectorUtils::Normalize(up);
            if (!CanNormalize(Math::VectorUtils::Cross(u, f)))
            {
                return false;
            }
            orientation = Math::QuaternionUtils::LookRotation(f, u);
            return true;
        }

        void BlendOrientation(const CameraProxy& a, const CameraProxy& b, float w, CameraProxy& out)
        {
            const Math::Vector3 forwardA(a.ForwardX, a.ForwardY, a.ForwardZ);
            const Math::Vector3 upA(a.UpX, a.UpY, a.UpZ);
            const Math::Vector3 rightA(a.RightX, a.RightY, a.RightZ);
            Math::Quaternion qa, qb;
            if (!TryGetOrientation(forwardA, upA, qa) ||
                !TryGetOrientation({b.ForwardX, b.ForwardY, b.ForwardZ}, {b.UpX, b.UpY, b.UpZ}, qb) ||
                !CanNormalize(rightA))
            {
                return;
            }

            // 元の右軸にも同じ差分回転を掛け、カメラが持つ右軸の符号を保つ。
            const auto rotation = Math::QuaternionUtils::Slerp(qa, qb, w);
            const auto delta = rotation * Math::QuaternionUtils::Conjugate(qa);
            const auto forward = Math::VectorUtils::Normalize(delta * forwardA);
            const auto up = Math::VectorUtils::Normalize(delta * upA);
            const auto right = Math::VectorUtils::Normalize(delta * rightA);
            out.ForwardX = forward.x;
            out.ForwardY = forward.y;
            out.ForwardZ = forward.z;
            out.UpX = up.x;
            out.UpY = up.y;
            out.UpZ = up.z;
            out.RightX = right.x;
            out.RightY = right.y;
            out.RightZ = right.z;
        }

        void BlendLens(const CameraProxy& a, const CameraProxy& b, float w, CameraProxy& out)
        {
            const auto& lensA = a.Cinematic.Lens;
            const auto& lensB = b.Cinematic.Lens;
            auto& lens = out.Cinematic.Lens;
            lens.SensorWidthMm = std::lerp(lensA.SensorWidthMm, lensB.SensorWidthMm, w);
            lens.SensorHeightMm = std::lerp(lensA.SensorHeightMm, lensB.SensorHeightMm, w);
            const float focalA = ResolveEffectiveFocalLengthMm(a);
            const float focalB = ResolveEffectiveFocalLengthMm(b);
            if (!IsPositiveFinite(focalA) || !IsPositiveFinite(focalB) || !IsPositiveFinite(lens.SensorHeightMm))
            {
                lens.FocalLengthMm = SelectFinite(lensA.FocalLengthMm, lensB.FocalLengthMm, w, 0.0f);
                out.FieldOfView = SelectFinite(a.FieldOfView, b.FieldOfView, w, CameraProxy{}.FieldOfView);
                return;
            }
            const double focal = std::exp(std::lerp(std::log(double(focalA)), std::log(double(focalB)), double(w)));
            lens.FocalLengthMm = (lensA.FocalLengthMm > 0.0f || lensB.FocalLengthMm > 0.0f)
                                     ? static_cast<float>(focal) : 0.0f;
            out.FieldOfView = static_cast<float>(std::atan(lens.SensorHeightMm / (2.0 * focal)) * 360.0 / std::numbers::pi);
        }

        float BlendStops(float a, float b, float w, float defaultValue)
        {
            if (!IsPositiveFinite(a) || !IsPositiveFinite(b))
            {
                return SelectFinite(a, b, w, defaultValue);
            }
            return static_cast<float>(std::exp2(std::lerp(std::log2(double(a)), std::log2(double(b)), double(w))));
        }

        void BlendExposure(const CameraProxy& a, const CameraProxy& b, float w, CameraProxy& out)
        {
            const CameraProxy defaults;
            const float aperture = BlendStops(a.Aperture, b.Aperture, w, defaults.Aperture);
            const float iso = BlendStops(a.ISO, b.ISO, w, defaults.ISO);
            const float ev = std::isfinite(a.EV100) && std::isfinite(b.EV100)
                                 ? std::lerp(a.EV100, b.EV100, w) : SelectFinite(a.EV100, b.EV100, w, defaults.EV100);
            const float ec = std::lerp(a.ExposureCompensation, b.ExposureCompensation, w);
            if (IsPositiveFinite(aperture) && IsPositiveFinite(iso))
            {
                const float shutter = static_cast<float>(double(aperture) * aperture * 100.0 / (iso * std::exp2(double(ev))));
                if (Core::Component::CameraComponent::TryBuildExposureSnapshot(aperture, shutter, iso, ec, out))
                {
                    return;
                }
            }
            // 再構築できなければ、シャッターと露出倍率を含む端点の露出一式へ戻す。
            out.Aperture = SelectFinite(a.Aperture, b.Aperture, w, defaults.Aperture);
            out.ISO = SelectFinite(a.ISO, b.ISO, w, defaults.ISO);
            out.ShutterSpeed = SelectFinite(a.ShutterSpeed, b.ShutterSpeed, w, defaults.ShutterSpeed);
            out.ExposureCompensation = SelectFinite(a.ExposureCompensation, b.ExposureCompensation, w, defaults.ExposureCompensation);
            out.EV100 = SelectFinite(a.EV100, b.EV100, w, defaults.EV100);
            out.Exposure = SelectFinite(a.Exposure, b.Exposure, w, defaults.Exposure);
            out.PreExposure = SelectFinite(a.PreExposure, b.PreExposure, w, defaults.PreExposure);
            out.InvPreExposure = SelectFinite(a.InvPreExposure, b.InvPreExposure, w, defaults.InvPreExposure);
        }
    }

    float ResolveEffectiveFocalLengthMm(const CameraProxy& camera)
    {
        const auto& lens = camera.Cinematic.Lens;
        if (!std::isfinite(lens.FocalLengthMm))
        {
            return 0.0f;
        }
        if (lens.FocalLengthMm > 0.0f)
        {
            return lens.FocalLengthMm;
        }
        if (!IsPositiveFinite(lens.SensorHeightMm) || !(camera.FieldOfView > 0.0f && camera.FieldOfView < 180.0f))
        {
            return 0.0f;
        }
        const double halfAngle = camera.FieldOfView * (std::numbers::pi / 360.0);
        const float focal = static_cast<float>(lens.SensorHeightMm / (2.0 * std::tan(halfAngle)));
        return IsPositiveFinite(focal) ? focal : 0.0f;
    }

    CameraProxy BlendCameraProxy(const CameraProxy& a, const CameraProxy& b, float w)
    {
        if (!(w > 0.0f))
        {
            return a;
        }
        if (w >= 1.0f)
        {
            return b;
        }

        CameraProxy out = w < 0.5f ? a : b;
        out.PositionX = std::lerp(a.PositionX, b.PositionX, w);
        out.PositionY = std::lerp(a.PositionY, b.PositionY, w);
        out.PositionZ = std::lerp(a.PositionZ, b.PositionZ, w);
        BlendOrientation(a, b, w, out);
        BlendLens(a, b, w, out);
        BlendExposure(a, b, w, out);

        const double dioptersA = a.FocusDistance > 0.0f ? 1.0 / a.FocusDistance : 0.0;
        const double dioptersB = b.FocusDistance > 0.0f ? 1.0 / b.FocusDistance : 0.0;
        if (dioptersA > 0.0 || dioptersB > 0.0)
        {
            out.FocusDistance = static_cast<float>(1.0 / std::lerp(dioptersA, dioptersB, double(w)));
        }

        const auto& cinematicA = a.Cinematic;
        const auto& cinematicB = b.Cinematic;
        auto& framing = out.Cinematic.Framing;
        const auto& framingA = cinematicA.Framing;
        const auto& framingB = cinematicB.Framing;
        framing.LetterboxAmount = std::lerp(framingA.LetterboxAmount, framingB.LetterboxAmount, w);
        if (framingA.LetterboxAmount > 0.0f && framingB.LetterboxAmount > 0.0f)
        {
            framing.LetterboxAspect = std::lerp(framingA.LetterboxAspect, framingB.LetterboxAspect, w);
        }
        else if (framingA.LetterboxAmount > 0.0f || framingB.LetterboxAmount > 0.0f)
        {
            framing.LetterboxAspect = framingA.LetterboxAmount > 0.0f ? framingA.LetterboxAspect : framingB.LetterboxAspect;
        }
        framing.FadeAmount = std::lerp(framingA.FadeAmount, framingB.FadeAmount, w);
        for (int channel = 0; channel < 3; ++channel)
        {
            framing.FadeColor[channel] = std::lerp(framingA.FadeColor[channel], framingB.FadeColor[channel], w);
        }
        out.Cinematic.Bokeh.BladeRotationRad = std::lerp(cinematicA.Bokeh.BladeRotationRad, cinematicB.Bokeh.BladeRotationRad, w);
        out.Cinematic.Bokeh.MaxCocRadiusFraction = std::lerp(cinematicA.Bokeh.MaxCocRadiusFraction, cinematicB.Bokeh.MaxCocRadiusFraction, w);
        out.Cinematic.Shutter.ShutterAngleDegrees = std::lerp(cinematicA.Shutter.ShutterAngleDegrees, cinematicB.Shutter.ShutterAngleDegrees, w);
        out.NearPlane = std::lerp(a.NearPlane, b.NearPlane, w);
        out.FarPlane = std::lerp(a.FarPlane, b.FarPlane, w);
        out.OrthoWidth = std::lerp(a.OrthoWidth, b.OrthoWidth, w);
        out.OrthoHeight = std::lerp(a.OrthoHeight, b.OrthoHeight, w);
        if (a.PostProcess.bValid && b.PostProcess.bValid)
        {
            out.PostProcess = Core::Rendering::PostProcessSettings::Lerp(a.PostProcess, b.PostProcess, w);
        }
        return out;
    }
}

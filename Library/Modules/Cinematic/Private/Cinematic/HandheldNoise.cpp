// 整数格子の勾配ノイズから手持ちの揺れを求め、カメラのローカル座標で適用する。
#include "Cinematic/HandheldNoise.h"
#include "Rendering/SceneProxy.h"
#include "Math/QuaternionUtils.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        bool HasAmplitude(float amplitude)
        {
            return std::isfinite(amplitude) && amplitude != 0.0f;
        }

        uint64_t Mix64(uint64_t value)
        {
            // SplitMix64 の混合で、隣り合う整数格子にも異なる勾配を割り当てる。
            value += 0x9e3779b97f4a7c15ULL;
            value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
            value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
            return value ^ (value >> 31);
        }

        double Gradient(uint64_t key, int64_t lattice)
        {
            const uint64_t bits = Mix64(key + static_cast<uint64_t>(lattice)) >> 32;
            return static_cast<double>(bits) * (2.0 / 4294967295.0) - 1.0;
        }

        double GradientNoise(uint64_t key, double x)
        {
            // double で小数部を表せない大きさでは必ず格子点にあり、勾配ノイズは 0。
            const double base = std::floor(x);
            if (!std::isfinite(x) || x == base)
            {
                return 0.0;
            }
            const int64_t lattice = static_cast<int64_t>(base);
            const double f = x - base;
            const double fade = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
            const double left = Gradient(key, lattice) * f;
            const double right = Gradient(key, lattice + 1) * (f - 1.0);
            return std::lerp(left, right, fade);
        }

        void RotateAround(const Math::Vector3& axis, float radians, Math::Vector3& first, Math::Vector3& second)
        {
            if (radians != 0.0f)
            {
                const Math::Quaternion rotation = Math::QuaternionUtils::FromAxisAngle(axis, radians);
                first = rotation * first;
                second = rotation * second;
            }
        }
    }

    bool IsHandheldEnabled(const HandheldSettings& settings)
    {
        return HasAmplitude(settings.PitchAmplitudeDegrees) || HasAmplitude(settings.YawAmplitudeDegrees)
            || HasAmplitude(settings.RollAmplitudeDegrees) || HasAmplitude(settings.PositionAmplitudeMeters[0])
            || HasAmplitude(settings.PositionAmplitudeMeters[1]) || HasAmplitude(settings.PositionAmplitudeMeters[2]);
    }

    HandheldOffset EvaluateHandheldNoise(const HandheldSettings& settings, double timeSeconds)
    {
        HandheldOffset offset;
        if (!IsHandheldEnabled(settings))
        {
            return offset;
        }

        const double time = std::isfinite(timeSeconds) ? timeSeconds : 0.0;
        const HandheldSettings defaults;
        const double baseFrequency = std::isfinite(settings.FrequencyHz) ? settings.FrequencyHz : defaults.FrequencyHz;
        const double lacunarity = std::isfinite(settings.Lacunarity) ? settings.Lacunarity : defaults.Lacunarity;
        const double gain = std::isfinite(settings.Gain) ? settings.Gain : defaults.Gain;
        const uint32_t octaves = std::clamp(settings.Octaves, 2u, 3u);

        const auto sample = [&](uint32_t component, float amplitude, double unitScale)
        {
            if (!HasAmplitude(amplitude))
            {
                return 0.0f;
            }

            double frequency = baseFrequency;
            double weight = 1.0;
            double sum = 0.0;
            double totalWeight = 0.0;
            for (uint32_t octave = 0; octave < octaves; ++octave)
            {
                const uint64_t key = (static_cast<uint64_t>(settings.Seed) << 32) | (component << 8) | octave;
                sum += weight * GradientNoise(Mix64(key), time * frequency);
                totalWeight += std::abs(weight);
                frequency *= lacunarity;
                weight *= gain;
            }
            return static_cast<float>((sum / totalWeight) * amplitude * unitScale);
        };

        constexpr double radiansPerDegree = std::numbers::pi / 180.0;
        offset.PitchRadians = sample(0, settings.PitchAmplitudeDegrees, radiansPerDegree);
        offset.YawRadians = sample(1, settings.YawAmplitudeDegrees, radiansPerDegree);
        offset.RollRadians = sample(2, settings.RollAmplitudeDegrees, radiansPerDegree);
        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            offset.Position[axis] = sample(3 + axis, settings.PositionAmplitudeMeters[axis], 1.0);
        }
        return offset;
    }

    void ApplyHandheldOffset(Core::Rendering::CameraProxy& camera, const HandheldOffset& offset)
    {
        Math::Vector3 right(camera.RightX, camera.RightY, camera.RightZ);
        Math::Vector3 up(camera.UpX, camera.UpY, camera.UpZ);
        Math::Vector3 forward(camera.ForwardX, camera.ForwardY, camera.ForwardZ);
        if (offset.Position[0] != 0.0f || offset.Position[1] != 0.0f || offset.Position[2] != 0.0f)
        {
            const Math::Vector3 delta = right * offset.Position[0] + up * offset.Position[1] + forward * offset.Position[2];
            camera.PositionX += delta.x;
            camera.PositionY += delta.y;
            camera.PositionZ += delta.z;
        }

        if (offset.YawRadians == 0.0f && offset.PitchRadians == 0.0f && offset.RollRadians == 0.0f)
        {
            return;
        }

        // 各回転で更新した軸を、次の回転軸として使う。
        RotateAround(up, offset.YawRadians, right, forward);
        RotateAround(right, offset.PitchRadians, forward, up);
        RotateAround(forward, offset.RollRadians, up, right);
        right = Math::VectorUtils::Normalize(right);
        up = Math::VectorUtils::Normalize(up);
        forward = Math::VectorUtils::Normalize(forward);
        camera.RightX = right.x;
        camera.RightY = right.y;
        camera.RightZ = right.z;
        camera.UpX = up.x;
        camera.UpY = up.y;
        camera.UpZ = up.z;
        camera.ForwardX = forward.x;
        camera.ForwardY = forward.y;
        camera.ForwardZ = forward.z;
    }
}

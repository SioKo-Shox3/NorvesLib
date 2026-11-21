#pragma once

#include <cstdint>

namespace NorvesLib::Modules::Cinematic
{
    enum class BlendCurve : uint8_t
    {
        Linear,
        EaseIn,
        EaseOut,
        EaseInOut,
    };

    struct BlendSpec
    {
        /// ブレンドにかける時間。タイムスケールの影響を受けない秒数（Unscaled）で指定する。
        float DurationSeconds = 0.0f;
        BlendCurve Curve = BlendCurve::EaseInOut;

        [[nodiscard]] bool IsCut() const { return !(DurationSeconds > 0.0f); }
    };

    struct ShotHandle
    {
        uint32_t Id = 0;

        [[nodiscard]] bool IsValid() const { return Id != 0; }
        bool operator==(const ShotHandle&) const = default;
    };

    /// 進行度を [0, 1] に収めて曲線を評価する。NaN は開始点として扱う。
    [[nodiscard]] float EvaluateBlendCurve(BlendCurve curve, float t);
}

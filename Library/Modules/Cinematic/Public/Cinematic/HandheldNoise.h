// ショット内の絶対時刻で決まる手持ちカメラの揺れ。
#pragma once

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct CameraProxy;
}

namespace NorvesLib::Modules::Cinematic
{
    struct HandheldSettings
    {
        uint32_t Seed = 0;
        /// カメラのローカル軸まわりの回転振幅（度）。
        float PitchAmplitudeDegrees = 0.0f, YawAmplitudeDegrees = 0.0f, RollAmplitudeDegrees = 0.0f;
        /// 右・上・前方向の移動振幅（m）。
        float PositionAmplitudeMeters[3] = {0.0f, 0.0f, 0.0f};
        float FrequencyHz = 0.5f;  // 基本周波数（Hz）。
        uint32_t Octaves = 3;      // 評価時に 2〜3 に収める。
        float Lacunarity = 2.0f;   // オクターブごとの周波数倍率。
        float Gain = 0.5f;         // オクターブごとの振幅倍率。
    };

    struct HandheldOffset
    {
        float PitchRadians = 0.0f, YawRadians = 0.0f, RollRadians = 0.0f;
        float Position[3] = {0.0f, 0.0f, 0.0f}; // カメラの右・上・前方向への移動量（m）。
    };

    /// 有限で 0 以外の振幅が一つでもあれば有効。
    [[nodiscard]] bool IsHandheldEnabled(const HandheldSettings& settings);

    /// ショット内の絶対時刻（秒）から揺れを求める。非有限の時刻は 0 秒として扱う。
    [[nodiscard]] HandheldOffset EvaluateHandheldNoise(const HandheldSettings& settings, double timeSeconds);

    /// 回転前のカメラの各軸に沿って移動し、ローカルのヨー・ピッチ・ロール順で回転する。
    /// 全成分が 0 の場合はカメラに書き込まない。
    void ApplyHandheldOffset(Core::Rendering::CameraProxy& camera, const HandheldOffset& offset);
}

// リバーブのプリセットと環境に応じた補間を定義する。
#pragma once

#include <cstdint>

#include "Container/StringView.h"

namespace NorvesLib::Modules::Audio
{
    enum class AudioReverbPresetId : uint8_t
    {
        Outdoor = 0,
        Forest = 1,
        Indoor = 2,
    };

    inline constexpr uint32_t kAudioReverbPresetCount = 3;
    /// 補間した値をバックエンドへ送る間隔の下限（秒）。
    inline constexpr float kAudioReverbMinUpdateIntervalSeconds = 0.1f;
    /// 送り直す変化量の閾値（各欄の範囲幅に対する変化の割合の最大値）。
    inline constexpr float kAudioReverbChangeThreshold = 0.005f;
    /// 環境入力を平滑化する一次系の時定数（秒）。
    inline constexpr float kAudioReverbEnvironmentTimeConstantSeconds = 0.25f;

    /**
     * I3DL2 相当のリバーブ値。補間のため全欄を浮動小数点で持ち、mB はバックエンドで整数に丸める。
     * プリセットの値は仮で、G16-GR73-SPATIAL-CHECK で作者が聴いて決める。
     */
    struct AudioReverbPreset
    {
        float WetDryMix = 100.0f;        ///< [0, 100] %。専用の submix はウェットだけを受けるので通常は 100。
        float Room = -1000.0f;           ///< [-10000, 0] mB。
        float RoomHF = -100.0f;          ///< [-10000, 0] mB。
        float RoomRolloffFactor = 0.0f;  ///< [0, 10]。
        float DecayTime = 1.49f;         ///< [0.1, 20] 秒。
        float DecayHFRatio = 0.83f;      ///< [0.1, 2]。
        float Reflections = -2602.0f;    ///< [-10000, 1000] mB。
        float ReflectionsDelay = 0.007f; ///< [0, 0.3] 秒。
        float Reverb = 200.0f;           ///< [-10000, 2000] mB。
        float ReverbDelay = 0.011f;      ///< [0, 0.1] 秒。
        float Diffusion = 100.0f;        ///< [0, 100] %。
        float Density = 100.0f;          ///< [0, 100] %。
        float HFReference = 5000.0f;     ///< [20, 20000] Hz。
    };

    /** 環境とゾーンから与えるリバーブ補間の入力。 */
    struct AudioReverbEnvironment
    {
        float Enclosure = 0.0f;     ///< 0 は屋外、1 は屋内。
        float CanopyDensity = 0.0f; ///< 0 は開けた場所、1 は密な森。
    };

    /** 識別子に対応する小文字名（outdoor、forest、indoor）を返す。範囲外なら空文字列を返す。 */
    [[nodiscard]] const char* GetAudioReverbPresetName(AudioReverbPresetId id) noexcept;
    /** 小文字名の完全一致で識別子を返す。失敗時は outId を保つ。 */
    [[nodiscard]] bool TryParseAudioReverbPresetName(Core::Container::AnsiStringView name, AudioReverbPresetId& outId) noexcept;
    /** Outdoor、Forest、Indoor にそれぞれ I3DL2 の PLAIN、FOREST、ROOM を返す。範囲外なら Outdoor を返す。 */
    [[nodiscard]] AudioReverbPreset MakeDefaultAudioReverbPreset(AudioReverbPresetId id) noexcept;
    /** 全欄の値 x が有限で、各欄の下限 ≤ x ≤ 上限を満たすかを返す。 */
    [[nodiscard]] bool IsValidAudioReverbPreset(const AudioReverbPreset& preset) noexcept;
    /** 入力の各値 x を clamp(x, 0, 1) に丸める。非有限値は 0 に置き換える。 */
    [[nodiscard]] AudioReverbEnvironment SanitizeAudioReverbEnvironment(const AudioReverbEnvironment& environment) noexcept;
    /**
     * 正規化した樹冠密度 c と閉鎖度 e から、各欄を lerp(lerp(Outdoor, Forest, c), Indoor, e) で求める。
     * lerp(a, b, t) = a + (b − a) × t。結果は各欄の範囲に丸め、非有限値は Outdoor の既定値に置き換える。
     */
    [[nodiscard]] AudioReverbPreset InterpolateAudioReverb(const AudioReverbPreset (&presets)[kAudioReverbPresetCount],
                                                           const AudioReverbEnvironment& environment) noexcept;
    /** 全欄の |a − b| / (上限 − 下限) の最大値を返す。いずれかの欄が非有限なら 1 を返す。 */
    [[nodiscard]] float ComputeAudioReverbChange(const AudioReverbPreset& a, const AudioReverbPreset& b) noexcept;
}

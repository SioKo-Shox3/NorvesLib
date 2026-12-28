// 雨で毛が濡れ、風や環境の乾きやすさ、身震いに応じて乾く過程を計算する。
#pragma once

namespace NorvesLib::Core::Rendering
{
    /// 雨量と雨の当たり方がともに 1 のときの濡れる速さ[1/s]。
    inline constexpr double CoatWettingRatePerSecond = 0.1;
    /// 身震いを続ける既定の時間[s]。
    inline constexpr float CoatShakeDefaultDurationSeconds = 1.5f;

    /** @brief 毛の乾く速さを決める係数。 */
    struct CoatWetnessParams
    {
        float DryTimeConstantSeconds = 120.0f;  ///< 無風で乾きやすさが 1 のときの時定数[s]。目安は 60〜180 秒。
        float WindDryingScale = 0.2f;           ///< 風速 1 m/s あたりの乾く速さの増加率[s/m]。既定では 5 m/s で 2 倍。
        float ShakeTimeConstantSeconds = 0.35f; ///< 身震いで水を振り落とす時定数[s]。
    };

    /** @brief 毛の濡れ度と身震いの状態。 */
    struct CoatWetnessState
    {
        double Wetness = 0.0;               ///< 0 で乾き、1 で最も濡れた状態。
        double ShakeRemainingSeconds = 0.0; ///< 身震いの残り時間[s]。正の無限大なら止めるまで続く。
    };

    /** @brief 更新する区間で一定とみなす環境。 */
    struct CoatWetnessEnvironment
    {
        float RainRate = 0.0f;     ///< 雨量 [0, 1]。RainIntensity と同じ無次元量。
        float RainExposure = 1.0f; ///< 雨の当たり方。0 で当たらず、1 ですべて当たる。
        float WindSpeed = 0.0f;    ///< 水平風速[m/s]。負の値は 0 とする。
        float DryFactor = 1.0f;    ///< 環境による乾きやすさの倍率。負の値は 0 とする。
    };

    /**
     * @brief 雨量と雨の当たり方を [0, 1] に収め、身震いの終了前後に分けて厳密解で濡れ度と残り時間を更新する。
     * 濡れ度が [0, 1] の範囲外、経過時間・残り時間・風の係数が負、時定数が 0 以下、
     * または残り時間の正の無限大を除く非有限値がある場合は、状態を変えずに false を返す。
     * 入力と状態が有効で時間が 0 秒なら、状態を変えずに true を返す。
     */
    bool AdvanceCoatWetness(CoatWetnessState& inOutState, double deltaSeconds, const CoatWetnessEnvironment& environment,
                            const CoatWetnessParams& params = {});
}

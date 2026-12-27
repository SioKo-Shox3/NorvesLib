// 雨量と雨の当たり方から、経過時間[s]に応じて毛の濡れ度を更新する。
// 雨の条件が一定なら、時間を分割しても丸め誤差の範囲で同じ濡れ度になる。
#pragma once

namespace NorvesLib::Core::Rendering
{
    /// 雨量と雨の当たり方がともに 1 のときの濡れる速さ[1/s]。
    inline constexpr double CoatWettingRatePerSecond = 0.1;
    /// 無風での乾く速さ[1/s]。
    inline constexpr double CoatDryingRatePerSecond = 1.0 / 120.0;

    /** @brief 毛の濡れ具合。 */
    struct CoatWetnessState
    {
        double Wetness = 0.0; ///< 0 で乾き、1 で最も濡れた状態。
    };

    /** @brief 更新する区間で一定とみなす雨の条件。 */
    struct CoatWetnessEnvironment
    {
        float RainRate = 0.0f;     ///< 雨量 [0, 1]。RainIntensity と同じ無次元量。
        float RainExposure = 1.0f; ///< 雨の当たり方。0 で当たらず、1 ですべて当たる。
    };

    /**
     * @brief 雨量と雨の当たり方をそれぞれ [0, 1] に収め、厳密解で経過時間[s]だけ濡れ度を進める。
     * 非有限の入力や状態、負の時間、[0, 1] の範囲外の濡れ度には、状態を変えずに false を返す。
     * 入力と状態が有効で時間が 0 秒なら、状態を変えずに true を返す。
     */
    bool AdvanceCoatWetness(CoatWetnessState& inOutState, double deltaSeconds, const CoatWetnessEnvironment& environment);
}

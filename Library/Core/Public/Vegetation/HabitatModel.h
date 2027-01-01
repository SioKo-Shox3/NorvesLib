#pragma once

#include <cstdint>

namespace NorvesLib::Core::Vegetation
{
    /** @brief 植物の生育に影響する環境条件。 */
    enum class HabitatCondition : uint8_t
    {
        Wetness,       // 湿り（0〜1）
        Flow,          // 流れ（0〜1）
        Sunlight,      // 日当たり（0〜1、平地は 0.5）
        WindExposure,  // 風当たり（0〜1）
        SoilDepth,     // 土の深さ（0〜1）
        Slope,         // 傾斜（度、水平は 0）
        Height,        // ワールド座標での高さ（m）
        WaterDistance, // 水からの距離（m）
        Count
    };

    inline constexpr uint32_t HabitatConditionCount = static_cast<uint32_t>(HabitatCondition::Count);

    /** @brief 適性を表す台形の 4 点。端とその側の適性 1 の境界が等しければ段になる。 */
    struct HabitatRange
    {
        float Min = 0.0f;      // 下端
        float IdealMin = 0.0f; // 適性 1 の下限
        float IdealMax = 0.0f; // 適性 1 の上限
        float Max = 0.0f;      // 上端
    };

    /** @brief ある地点で値が得られた条件とその値。 */
    struct HabitatSample
    {
        float Values[HabitatConditionCount] = {};
        uint32_t ValueMask = 0;

        /** @brief 条件の値を記録し、対応するビットを立てる。 */
        void Set(HabitatCondition condition, float value) noexcept;
    };

    /** @brief 種ごとの生育条件と適性に加える雑音の設定。 */
    struct HabitatRule
    {
        HabitatRange Ranges[HabitatConditionCount] = {};
        uint32_t RangeMask = 0;
        float NoiseAmplitude = 0.0f;   // 雑音の大きさ（0〜1）
        float NoiseScaleMeters = 8.0f; // 雑音の格子の間隔（m）。8 m は仮の値。

        /** @brief 条件の範囲を記録し、対応するビットを立てる。 */
        void SetRange(HabitatCondition condition, const HabitatRange& range) noexcept;
    };

    /** @brief 4 点がすべて有限で、同じ値を許す昇順かを調べる。 */
    bool IsValidHabitatRange(const HabitatRange& range) noexcept;

    /** @brief 1 条件の値から台形に沿って 0〜1 の適性を返す。 */
    float EvaluateHabitatRange(const HabitatRange& range, float value) noexcept;

    /** @brief 範囲と値がそろった条件の適性の最小値を返す。該当する条件がなければ 1 を返す。 */
    float EvaluateHabitat(const HabitatRule& rule, const HabitatSample& sample) noexcept;

    /** @brief ワールド座標と格子の間隔、シードから滑らかな雑音（−1〜1）を求める。 */
    float SampleHabitatNoise(double worldX, double worldZ, float scaleMeters, uint64_t seed) noexcept;

    /**
     * @brief 地点の適性に雑音を加え、0〜1 に収めて返す。
     * 種ごとに異なる seed を渡すと種どうしの境が不規則に崩れる。
     */
    float EvaluateHabitatAt(const HabitatRule& rule, const HabitatSample& sample,
                            double worldX, double worldZ, uint64_t seed) noexcept;
} // namespace NorvesLib::Core::Vegetation

// 知覚に応じて好感を更新し、対象との距離や視線、姿勢を決める。
#pragma once

#include "AI/Behavior/BehaviorTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core
{
    class JsonValue;
}

namespace NorvesLib::Modules::AI
{
    /// 接近に反応する速さの閾値（m/s）と、各出来事による毎秒の変化量。
    struct AffinityEventParams
    {
        float ApproachSpeedThreshold = 2.0f;
        float ApproachFearGain = 0.15f;
        float ApproachTrustLoss = 0.05f;
        float DwellTrustGain = 0.004f;
        float DwellFamiliarityGain = 0.002f;
        float CloseFearGain = 0.05f;
        float NoiseFearGain = 0.2f;
        float NoiseCuriosityGain = 0.1f;
    };

    struct AffinityParams
    {
        AffinityValues Baseline{0.3f, 0.1f, 0.4f, 0.0f};
        AffinityValues HalfLifeSeconds{90.0f, 6.0f, 20.0f, 600.0f}; ///< 基準値との差が半分になる秒数。
        AffinityEventParams Events;
    };

    struct AffinityObservation
    {
        bool bSubjectVisible = false;
        float Distance = -1.0f; ///< 対象までの距離（m）。不明なら −1。
        float ApproachSpeed = 0.0f; ///< 対象が近づく向きを正とする速さ（m/s）。
        bool bInsideBand = false; ///< 対象が好む距離帯の中にいるか。
        bool bTooClose = false; ///< 対象までの距離が距離帯の下限を下回るか。
        float NoiseStrength = 0.0f; ///< 騒音の強さ（0〜1）。
    };

    class AffinityState
    {
    public:
        void Reset(const AffinityValues& initial);
        const AffinityValues& Get() const { return m_Values; }

        /// 出来事を反映してから、各値を個体ごとの基準値に近づける。dt は秒単位。
        void Update(const AffinityParams& params, const AffinityValues& baseline,
                    const AffinityObservation& observation, float dt);

    private:
        AffinityValues m_Values;
    };

    struct AffinityMapRow
    {
        float Trust = 0.0f;
        AffinityMapOutput Output;
    };

    /// 既定の表は信頼が 0 で 4〜6 m、1 で 2〜4 m の 2 行。恐れが 0.55 を超えると
    /// 距離帯を広げ、0.85 以上で 6〜10 m にする。ほかの項目は AffinityMapOutput の既定値を使う。
    class AffinityBehaviorMap
    {
    public:
        /// 信頼の順序と恐れの閾値を検査し、失敗した場合は前の表を保つ。
        bool Configure(Core::Container::VariableArray<AffinityMapRow> rows, const AffinityMapOutput& fearRow,
                       float fearThreshold, float fearFull, Core::Container::String& error);

        /// 信頼を挟む 2 行を補間し、恐れの強さに応じて警戒時の値に近づける。
        AffinityMapOutput Evaluate(const AffinityValues& values) const;

    private:
        Core::Container::VariableArray<AffinityMapRow> m_Rows{{0.0f, {4.0f, 6.0f}}, {1.0f, {}}};
        AffinityMapOutput m_FearRow{6.0f, 10.0f};
        float m_FearThreshold = 0.55f;
        float m_FearFull = 0.85f;
    };

    /// 好感の設定と表をまとめて読み込む。失敗した場合はどちらも変更しない。
    bool ParseAffinityJson(const Core::JsonValue& affinity, const Core::Container::String& path,
                           AffinityParams& params, AffinityBehaviorMap& map, Core::Container::String& error);
}

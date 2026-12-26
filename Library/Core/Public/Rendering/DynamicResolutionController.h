#pragma once

#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct DynamicResolutionSettings
    {
        float TargetGpuMs = 0.0f; // 0 以下または非有限なら段を変えない。
        float MinScale = 1.0f;
        float MaxScale = 1.0f;
        // 順不同。範囲内に段がなければ MaxScale の 1 段を使う。
        Container::VariableArray<float> Steps;
    };

    struct DynamicResolutionSample
    {
        uint64_t FrameNumber = 0u;
        float GpuMs = 0.0f;
    };

    // GameThread で GPU 時間の標本から描画倍率を選ぶ。
    // nextFrameNumber は次に作る描画パケットの番号で、新しい倍率を使う最初のフレームを示す。
    class DynamicResolutionController
    {
    public:
        void Configure(const DynamicResolutionSettings& settings, uint64_t nextFrameNumber);
        // 目標と段の並びを保ち、最大の倍率から数え直す。
        void Restart(uint64_t nextFrameNumber);
        // 次のフレームから段を変えるときだけ true を返す。
        bool AddSample(const DynamicResolutionSample& sample, uint64_t nextFrameNumber);

        bool IsActive() const;
        float GetScale() const;
        float GetTargetGpuMs() const;
        // 初期値を求めるだけの標本がない間は 0 を返す。
        float GetSmoothedGpuMs() const;
        // 使える倍率を大きい順に返す。
        const Container::VariableArray<float>& GetSteps() const;

    private:
        // スパイクを含む直近の標本から中央値を求める。
        static constexpr uint32_t MedianWindowSize = 15u;

        void BeginStep(uint32_t index, uint64_t nextFrameNumber);
        double GetMedianGpuMs() const;
        bool UpdateSmoothedGpuMs(float gpuMs);

        Container::VariableArray<float> m_Steps = {1.0f};
        uint32_t m_StepIndex = 0u;
        float m_TargetGpuMs = 0.0f;
        uint64_t m_FirstFrameNumber = 0u;
        uint64_t m_LastSampleFrameNumber = 0u;

        float m_Window[MedianWindowSize] = {};
        uint32_t m_WindowCount = 0u;
        uint32_t m_WriteIndex = 0u;
        double m_SmoothedGpuMs = 0.0;
        uint32_t m_OverBudgetCount = 0u;
        uint32_t m_UnderBudgetCount = 0u;

        struct RaiseHistory
        {
            double BeforeGpuMs = 0.0;     // 計算値を超えて 1 段上げる直前の平滑値。0 なら履歴なし。
            double RetryLimitMs = 0.0;    // 元の段で上げ直せる平滑値の上限。0 なら制限なし。
        };
        RaiseHistory m_RaiseHistory;
    };
} // namespace NorvesLib::Core::Rendering

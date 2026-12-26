#include "Rendering/DynamicResolutionController.h"

#include "Rendering/QualitySettings.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr float ScaleTolerance = 1e-4f;       // 範囲の境目で許容する倍率の誤差。
        constexpr uint32_t InitialSampleCount = 5u;  // この件数の中央値から平滑化を始める。
        constexpr double SpikeRatio = 3.0;           // 直前の中央値のこの倍数を超えた標本は窓だけに残す。
        constexpr double EmaAlpha = 0.1;             // 指数移動平均で新しい標本に掛ける重み。
        constexpr double LowerScaleRatio = 1.05;     // 目標に対してこの比率を超えたら下げる候補。
        constexpr double RaiseScaleRatio = 0.80;     // 目標に対してこの比率を下回ったら上げる候補。
        constexpr double LoadChangeRatio = 1.1;      // 上げる前の平滑値のこの倍数を超えたら、負荷が変わったとみなす。
        constexpr uint32_t LowerScaleCount = 8u;     // 下げるまでに必要な連続標本数。
        constexpr uint32_t RaiseScaleCount = 90u;    // 上げるまでに必要な連続標本数。
        constexpr uint64_t MinStepInterval = 60u;    // 同じ段を保つ最短のフレーム数。
    }

    void DynamicResolutionController::Configure(const DynamicResolutionSettings& settings, uint64_t nextFrameNumber)
    {
        m_TargetGpuMs = std::isfinite(settings.TargetGpuMs) && settings.TargetGpuMs > 0.0f ? settings.TargetGpuMs : 0.0f;
        const float maxScale = std::isfinite(settings.MaxScale) ? settings.MaxScale : 1.0f;
        const float minScale = std::isfinite(settings.MinScale) ? std::min(settings.MinScale, maxScale) : maxScale;
        m_Steps.clear();
        for (float scale : settings.Steps)
        {
            if (std::isfinite(scale) && scale >= minScale - ScaleTolerance && scale <= maxScale + ScaleTolerance)
            {
                // 誤差を許して取り込んだ段も、実際に返す倍率は範囲内に収める。
                m_Steps.push_back(std::clamp(scale, minScale, maxScale));
            }
        }
        if (m_Steps.empty())
        {
            m_Steps.push_back(maxScale);
        }
        std::sort(m_Steps.rbegin(), m_Steps.rend());
        m_Steps.erase(std::unique(m_Steps.begin(), m_Steps.end()), m_Steps.end());
        if (m_Steps.size() > MaxDynamicResolutionStepCount)
        {
            m_Steps.resize(MaxDynamicResolutionStepCount);
        }
        Restart(nextFrameNumber);
    }

    void DynamicResolutionController::Restart(uint64_t nextFrameNumber)
    {
        BeginStep(0u, nextFrameNumber);
    }

    void DynamicResolutionController::BeginStep(uint32_t index, uint64_t nextFrameNumber)
    {
        m_StepIndex = index;
        m_FirstFrameNumber = nextFrameNumber;
        m_WindowCount = 0u;
        m_WriteIndex = 0u;
        m_SmoothedGpuMs = 0.0;
        m_RaiseHistory = {};
        m_OverBudgetCount = 0u;
        m_UnderBudgetCount = 0u;
    }

    double DynamicResolutionController::GetMedianGpuMs() const
    {
        float sorted[MedianWindowSize];
        std::copy_n(m_Window, m_WindowCount, sorted);
        std::sort(sorted, sorted + m_WindowCount);
        const uint32_t middle = m_WindowCount / 2u;
        if (m_WindowCount % 2u != 0u)
        {
            return sorted[middle];
        }
        return (static_cast<double>(sorted[middle - 1u]) + sorted[middle]) * 0.5;
    }

    bool DynamicResolutionController::UpdateSmoothedGpuMs(float gpuMs)
    {
        // 判定には追加前の中央値を使う。重い状態が続けば、窓の中央値もそれに追いつく。
        const bool bSpike = m_WindowCount + 1u >= InitialSampleCount && gpuMs > SpikeRatio * GetMedianGpuMs();
        m_Window[m_WriteIndex] = gpuMs;
        m_WriteIndex = (m_WriteIndex + 1u) % MedianWindowSize;
        m_WindowCount = std::min(m_WindowCount + 1u, MedianWindowSize);

        if (m_WindowCount < InitialSampleCount)
        {
            return false;
        }
        if (m_WindowCount == InitialSampleCount)
        {
            // 初期値は必ず中央値とし、最後の標本がスパイクなら連続数には含めない。
            m_SmoothedGpuMs = GetMedianGpuMs();
        }
        else if (!bSpike)
        {
            m_SmoothedGpuMs += EmaAlpha * (gpuMs - m_SmoothedGpuMs);
        }
        return !bSpike;
    }

    bool DynamicResolutionController::AddSample(const DynamicResolutionSample& sample, uint64_t nextFrameNumber)
    {
        // 前の倍率で描いたフレームの結果や、遅れて届いた古い標本を混ぜない。
        if (!IsActive() || !std::isfinite(sample.GpuMs) || sample.GpuMs <= 0.0f ||
            sample.FrameNumber < m_FirstFrameNumber ||
            (m_WindowCount != 0u && sample.FrameNumber <= m_LastSampleFrameNumber))
        {
            return false;
        }
        m_LastSampleFrameNumber = sample.FrameNumber;
        if (!UpdateSmoothedGpuMs(sample.GpuMs))
        {
            return false;
        }

        m_OverBudgetCount = m_SmoothedGpuMs > m_TargetGpuMs * LowerScaleRatio
            ? std::min(m_OverBudgetCount + 1u, LowerScaleCount) : 0u;
        m_UnderBudgetCount = m_SmoothedGpuMs < m_TargetGpuMs * RaiseScaleRatio
            ? std::min(m_UnderBudgetCount + 1u, RaiseScaleCount) : 0u;

        if (m_RaiseHistory.RetryLimitMs > 0.0)
        {
            if (m_SmoothedGpuMs > m_RaiseHistory.BeforeGpuMs * LoadChangeRatio)
            {
                m_RaiseHistory = {};
            }
        }
        else if (m_RaiseHistory.BeforeGpuMs > 0.0 && m_OverBudgetCount == 0u)
        {
            // 上げた先で一度でも下げる基準に収まれば、その後の超過は負荷の変化として扱う。
            m_RaiseHistory = {};
        }

        const bool bLower = m_OverBudgetCount >= LowerScaleCount;
        if ((!bLower && m_UnderBudgetCount < RaiseScaleCount) ||
            nextFrameNumber < m_FirstFrameNumber || nextFrameNumber - m_FirstFrameNumber < MinStepInterval)
        {
            return false;
        }

        if (!bLower && (m_StepIndex == 0u ||
            (m_RaiseHistory.RetryLimitMs > 0.0 && m_SmoothedGpuMs > m_RaiseHistory.RetryLimitMs)))
        {
            return false;
        }

        const double ideal = GetScale() * std::sqrt(m_TargetGpuMs / m_SmoothedGpuMs);
        const auto last = static_cast<uint32_t>(m_Steps.size() - 1u);
        // 計算値以下で最大の段を選ぶ。なければ下げるときは最小、上げるときはすぐ上の段を選ぶ。
        const uint32_t limit = bLower ? last : m_StepIndex - 1u;
        uint32_t candidate = bLower ? std::min(m_StepIndex + 1u, last) : 0u;
        while (candidate < limit && m_Steps[candidate] > ideal)
        {
            ++candidate;
        }
        if (candidate == m_StepIndex)
        {
            return false;
        }

        // BeginStep で履歴を消すので、次の段で使う値だけを引き継ぐ。
        RaiseHistory nextHistory;
        if (!bLower && m_Steps[candidate] > ideal)
        {
            nextHistory.BeforeGpuMs = m_SmoothedGpuMs;
        }
        else if (bLower && m_RaiseHistory.BeforeGpuMs > 0.0 && candidate == m_StepIndex + 1u)
        {
            // 元の段に戻る場合は、上げた先の予想時間が目標以下になるまで上げ直さない。
            nextHistory.BeforeGpuMs = m_RaiseHistory.BeforeGpuMs;
            nextHistory.RetryLimitMs = nextHistory.BeforeGpuMs * m_TargetGpuMs / m_SmoothedGpuMs;
        }
        BeginStep(candidate, nextFrameNumber);
        m_RaiseHistory = nextHistory;
        return true;
    }

    bool DynamicResolutionController::IsActive() const
    {
        return m_TargetGpuMs > 0.0f && m_Steps.size() >= 2u;
    }

    float DynamicResolutionController::GetScale() const
    {
        return m_Steps[m_StepIndex];
    }

    float DynamicResolutionController::GetTargetGpuMs() const
    {
        return m_TargetGpuMs;
    }

    float DynamicResolutionController::GetSmoothedGpuMs() const
    {
        return static_cast<float>(m_SmoothedGpuMs);
    }

    const Container::VariableArray<float>& DynamicResolutionController::GetSteps() const
    {
        return m_Steps;
    }
} // namespace NorvesLib::Core::Rendering

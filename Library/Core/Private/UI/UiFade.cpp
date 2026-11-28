// 実時間の経過から全画面の板の不透明度を求める。
#include "UI/UiFade.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::UI
{
    namespace
    {
        float ClampAlpha(float value)
        {
            return std::isnan(value) ? 0.0f : std::clamp(value, 0.0f, 1.0f);
        }
    }

    void UiFade::Start(const UiFadeRequest& request, CompletionDelegate onComplete)
    {
        m_Request = request;
        m_Request.FromAlpha = ClampAlpha(request.FromAlpha);
        m_Request.ToAlpha = ClampAlpha(request.ToAlpha);
        m_Request.DurationSeconds = std::max(0.0f, request.DurationSeconds);
        m_Request.HoldSeconds = std::max(0.0f, request.HoldSeconds);
        m_Alpha = m_Request.DurationSeconds > 0.0f ? m_Request.FromAlpha : m_Request.ToAlpha;
        m_ElapsedSeconds = 0.0;
        m_OnComplete = std::move(onComplete);
        m_bRunning = true;
    }

    void UiFade::Tick(float realDeltaSeconds)
    {
        if (!m_bRunning)
        {
            return;
        }
        if (std::isfinite(realDeltaSeconds) && realDeltaSeconds > 0.0f)
        {
            m_ElapsedSeconds += realDeltaSeconds;
        }
        if (m_ElapsedSeconds < m_Request.DurationSeconds)
        {
            const float t = static_cast<float>(m_ElapsedSeconds / m_Request.DurationSeconds);
            m_Alpha = std::lerp(m_Request.FromAlpha, m_Request.ToAlpha, EvaluateCurve(m_Request.Curve, t));
            return;
        }
        m_Alpha = m_Request.ToAlpha;
        if (m_ElapsedSeconds - m_Request.DurationSeconds < m_Request.HoldSeconds)
        {
            return;
        }

        m_bRunning = false;
        auto onComplete = std::move(m_OnComplete);
        onComplete.InvokeIfBound();
    }

    void UiFade::Cancel()
    {
        m_bRunning = false;
        m_OnComplete.Clear();
    }

    void UiFade::SetImmediate(float alpha)
    {
        Cancel();
        m_Alpha = ClampAlpha(alpha);
    }

    Math::Vector4 UiFade::GetBoardTintLinear() const
    {
        auto tint = m_Request.ColorLinear;
        tint.w *= m_Alpha;
        return tint;
    }

    float UiFade::EvaluateCurve(UiFadeCurve curve, float t)
    {
        t = ClampAlpha(t);
        switch (curve)
        {
        case UiFadeCurve::EaseIn:
            return t * t;
        case UiFadeCurve::EaseOut:
            return t * (2.0f - t);
        case UiFadeCurve::EaseInOut:
            return t * t * (3.0f - 2.0f * t);
        case UiFadeCurve::Linear:
        default:
            return t;
        }
    }
} // namespace NorvesLib::Core::UI

// 実時間で進む全画面のフェード。
#pragma once

#include "Delegate/Delegate.h"
#include "Math/Vector4.h"
#include <cstdint>

namespace NorvesLib::Core::UI
{
    enum class UiFadeCurve : uint8_t
    {
        Linear, EaseIn, EaseOut, EaseInOut
    };

    struct UiFadeRequest
    {
        float FromAlpha = 0.0f;
        float ToAlpha = 1.0f;
        float DurationSeconds = 0.3f;
        float HoldSeconds = 0.0f;
        UiFadeCurve Curve = UiFadeCurve::Linear;
        /// 板の線形色。アルファ成分はフェードが最大のときの不透明度。
        Math::Vector4 ColorLinear{0.0f, 0.0f, 0.0f, 1.0f};
    };

    /// GameThread 専用。実時間で進み、ゲームのポーズや時間倍率に左右されない。
    class UiFade
    {
    public:
        using CompletionDelegate = Delegate<void>;

        /// 進行中の要求は完了通知を呼ばずに置き換える。直後の値は FromAlpha、
        /// 遷移時間が 0 以下なら ToAlpha。完了通知は保持を終えた Tick 内で一度だけ呼ぶ。
        void Start(const UiFadeRequest& request, CompletionDelegate onComplete = {});
        void Tick(float realDeltaSeconds);
        /// 完了通知を破棄し、現在の不透明度で止める。
        void Cancel();
        void SetImmediate(float alpha);
        float GetAlpha() const { return m_Alpha; }
        Math::Vector4 GetBoardTintLinear() const;
        bool IsRunning() const { return m_bRunning; }
        bool IsVisible() const { return GetBoardTintLinear().w > 0.0f; }
        static float EvaluateCurve(UiFadeCurve curve, float t);

    private:
        UiFadeRequest m_Request;
        CompletionDelegate m_OnComplete;
        double m_ElapsedSeconds = 0.0;
        float m_Alpha = 0.0f;
        bool m_bRunning = false;
    };
} // namespace NorvesLib::Core::UI

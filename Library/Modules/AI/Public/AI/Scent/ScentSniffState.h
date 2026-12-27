#pragma once

#include "Delegate/MulticastDelegate.h"
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    /// 嗅ぐ操作の各段階にかける秒数。既定値は調整用の仮値で、実測による根拠はない。
    struct ScentSniffSettings
    {
        float FadeInSeconds = 0.4f;
        float HoldSeconds = 6.0f;
        float FadeOutSeconds = 0.4f;
        float CooldownSeconds = 1.0f;

        /// すべての秒数が有限かつ 0 以上なら真を返す。
        bool IsValid() const;
    };

    /// 嗅ぐ操作の待機、立ち上がり、保持、減衰、再入力待ちを表す。
    enum class EScentSniffPhase : uint8_t
    {
        Idle,
        FadeIn,
        Hold,
        FadeOut,
        Cooldown
    };

    /// 嗅ぐ操作の経過時間と強度を固定ステップで更新する。
    class ScentSniffState
    {
    public:
        /// 次の固定ステップから使う秒数を設定する。不正な値なら以前の設定を保ち、偽を返す。
        bool SetSettings(const ScentSniffSettings& settings);

        /// 現在の設定を返す。
        const ScentSniffSettings& GetSettings() const { return m_Settings; }

        /// 待機中なら嗅ぎ始めて真を返す。
        bool RequestStart();

        /// 立ち上がり中または保持中なら、その時点の強度から減衰を始める。
        void Cancel();

        /// 正の有限な秒数だけ進める。ポーズ中は呼び出し側が更新を止める。
        void AdvanceFixed(float fixedDeltaSeconds);

        /// 直前と現在の固定ステップの強度を補間する。補間係数は 0～1 に収める。
        float GetDisplayIntensity(float alpha) const;

        /// 現在の固定ステップの強度を 0～1 で返す。
        float GetIntensity() const { return m_Intensity; }

        /// 現在の段階を返す。
        EScentSniffPhase GetPhase() const { return m_Phase; }

        /// 現在の段階に入ってからの秒数を返す。待機中は 0。
        float GetPhaseElapsed() const { return static_cast<float>(m_PhaseElapsed); }

        /// 立ち上がり、保持、減衰のいずれかなら真を返す。
        bool IsSniffing() const;

        /// 再入力待ちなら真を返す。
        bool IsCoolingDown() const { return m_Phase == EScentSniffPhase::Cooldown; }

        /// 設定と通知先を保ち、通知を出さずに待機状態に戻す。
        void Reset();

        /// 嗅ぎ始めて立ち上がりに入ったときに通知する。
        Core::MulticastDelegate<> OnSniffStarted;

        /// 減衰が終わり、再入力待ちに入ったときに通知する。
        Core::MulticastDelegate<> OnSniffEnded;

    private:
        ScentSniffSettings m_Settings;
        EScentSniffPhase m_Phase = EScentSniffPhase::Idle;
        double m_PhaseElapsed = 0.0;
        float m_PreviousIntensity = 0.0f;
        float m_Intensity = 0.0f;
        float m_FadeOutStartIntensity = 0.0f;
    };
} // namespace NorvesLib::Modules::AI

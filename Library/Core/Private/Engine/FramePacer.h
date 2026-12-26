// GameThread で次のフレームの開始時刻と、窓の状態に応じた描画と待機の方針を決める。
#pragma once

#include <cstdint>

namespace NorvesLib::Core::Engine
{
    namespace Detail
    {
        /// 待ち時間の最後にスピンする長さ（ナノ秒）。
        inline constexpr int64_t FramePacerSpinTailNanoseconds = 500'000;

        /// std::chrono::steady_clock のナノ秒単位の時刻から、スピンを除いて眠る長さを求める。
        /// 目標時刻を過ぎていれば 0 を返し、時計が戻っても 1 フレーム分を上限とする。
        int64_t ComputeSleepNanoseconds(int64_t frameStart, int64_t now, int64_t interval, int64_t spinTail);

        /// 窓の状態に応じてこのフレームに適用する描画と待機の方針。
        struct BackgroundFramePolicy
        {
            uint32_t FrameRateLimit = 0;            ///< フレームレートの上限（fps）。0 は無制限。
            bool bSkipRender = false;               ///< 描画を飛ばすか。
            uint32_t MinimizedWaitMilliseconds = 0; ///< 最小化中にメッセージを待つ最長時間（ミリ秒）。0 は待たない。
        };

        /// 最小化中は描画を飛ばし、背面では有効な上限のうち小さい方を使う。
        BackgroundFramePolicy SelectBackgroundFramePolicy(bool bForeground, bool bMinimized,
            uint32_t frameRateLimit, uint32_t backgroundFrameRateLimit, uint32_t minimizedWaitMilliseconds);
    } // namespace Detail

    /// GameThread 専用。std::chrono::steady_clock の時間軸で次の開始時刻をナノ秒単位で管理する。
    class FramePacer
    {
    public:
        /// 上限（fps）が変わったら、次の AdvanceTarget で予定を数え直す。0 は無制限。
        void SetFrameRateLimit(uint32_t framesPerSecond);
        /// 現在の上限（fps）を返す。0 は無制限。
        uint32_t GetFrameRateLimit() const;
        /// 予定を捨て、次の AdvanceTarget で渡されたフレームの開始時刻から数え直す。
        void Reset();
        /// フレームの終わりに呼び、次の開始予定時刻(ナノ秒)を返す。frameStart はこのフレームの Tick の開始の実測時刻。
        /// 予定が無い(初回・Reset の後・上限の変更の後)ときは frameStart を起点に数え、目標を過ぎていれば待たない。
        /// 待たない場合は now を返す。
        int64_t AdvanceTarget(int64_t frameStart, int64_t now);

    private:
        uint32_t m_FrameRateLimit = 0; ///< フレームレートの上限（fps）。
        int64_t m_NextFrameStart = 0;  ///< 次のフレームの開始予定時刻（ナノ秒）。
        uint64_t m_RemainderUnits = 0; ///< 1 秒のナノ秒数を上限で割った余りの累計。上限に達するごとに 1 ナノ秒を加える。
        bool m_bScheduled = false;     ///< 開始予定時刻が有効か。
    };
} // namespace NorvesLib::Core::Engine

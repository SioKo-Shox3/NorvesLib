#pragma once

#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core::Vegetation
{
    /** @brief 1 刻みの中で、宣言順に実行する段の種類。 */
    enum class WorldSimulationPhase : uint8_t
    {
        TrailDeposit,       // 踏み跡を足す
        TrailRecovery,      // 踏み跡が戻る
        VegetationTarget,   // 植生を抑える入力を反映して目標を求める
        VegetationApproach  // 植生が目標に近づく
    };

    struct WorldSimulationStep
    {
        uint64_t StepIndex; // 実行中の刻みの番号。1 から始まる。
        double StepDays;
    };

    /** @brief 時計が借用する段。所有者は破棄する前にすべての登録を解除すること。 */
    class IWorldSimulationStage
    {
    public:
        virtual ~IWorldSimulationStage() = default;
        virtual void OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept = 0;
    };

    struct WorldSimulationClockConfig
    {
        double StepDays = 1.0; // 既定の 1 日は仮の値。
    };

    /** @brief 保存と復元の間で丸め誤差が生じないよう、時間は整数のまま渡す。 */
    struct WorldSimulationClockState
    {
        int64_t StepMicroseconds = 0;
        uint64_t StepIndex = 0;
        int64_t RemainderMicroseconds = 0;
    };

    /** @brief GameThread 専用。Advance で渡された日数だけ、固定の刻みで進む時計。 */
    class WorldSimulationClock
    {
    public:
        WorldSimulationClock() = default;
        WorldSimulationClock(const WorldSimulationClock&) = delete;
        WorldSimulationClock& operator=(const WorldSimulationClock&) = delete;
        WorldSimulationClock(WorldSimulationClock&&) = delete;
        WorldSimulationClock& operator=(WorldSimulationClock&&) = delete;

        /**
         * @brief 通算が 0 のときだけ刻みを設定する。仮の範囲は 0.001 日以上 3650 日以下。
         * 途中で変えると、読み込みを解除したチャンクが記録した刻みの番号の意味が変わる。
         */
        bool SetConfig(const WorldSimulationClockConfig& config) noexcept;

        /** @brief 同じ種類の段は登録順に呼ぶ。無効な種類、null、同じ組の重複、Advance 中の登録は拒む。 */
        bool RegisterStage(WorldSimulationPhase phase, IWorldSimulationStage* pStage) noexcept;
        /** @brief 指定した組を解除する。Advance の途中でも解除した時点から呼び出しを止める。 */
        bool UnregisterStage(WorldSimulationPhase phase, IWorldSimulationStage* pStage) noexcept;

        /**
         * @brief 有限で 0 以上の日数を加え、完了した刻みの数を任意の出力先に書く。
         * 日数が不正な場合、再入した場合、通算が表せない場合は時計も出力先も変えずに false を返す。
         */
        bool Advance(double days, uint64_t* pOutStepCount = nullptr) noexcept;

        /** @brief 完了した刻みの番号。N 番の刻みを実行中は N − 1 を返す。 */
        uint64_t GetStepIndex() const noexcept;
        double GetStepDays() const noexcept;
        /** @brief 段の実行中は端数を 0 として返す。 */
        double GetRemainderDays() const noexcept;
        /** @brief N 番の刻みの段では、直前の境目（N − 1 刻み分）の通算日数を返す。 */
        double GetTotalDays() const noexcept;

        /**
         * @brief 設定と登録を残して通算を 0 に戻す。Advance 中は false を返す。
         * 段には通知しないため、時計だけをリセットせず、段の所有者と一緒に初期状態に戻すこと。
         */
        bool Reset() noexcept;

        /** @brief N 番の刻みの段では、完了した刻みの番号を N − 1、端数を 0 として記録する。 */
        WorldSimulationClockState CaptureState() const noexcept;
        /**
         * @brief 通算を保って現在の刻みで復元する。刻みが異なれば出力先に true を書く。
         * 保存値が不正な場合と Advance 中は時計も出力先も変えずに false を返す。
         */
        bool RestoreState(const WorldSimulationClockState& state, bool* pOutStepChanged = nullptr) noexcept;

    private:
        friend class Vegetation;
        friend class TrailDepositQueue;

        bool IsBusy() const noexcept
        {
            return m_bAdvancing || (m_pReadingInput && *m_pReadingInput);
        }

        struct Registration
        {
            WorldSimulationPhase Phase;
            IWorldSimulationStage* pStage;
        };

        static constexpr int64_t MicrosecondsPerDay = 86'400'000'000;
        int64_t m_StepMicroseconds = MicrosecondsPerDay;
        int64_t m_TotalMicroseconds = 0;
        Container::VariableArray<Registration> m_Stages;
        // Vegetation が所有する場合は、入力を問い合わせている間も時計を動かさない。
        const bool* m_pReadingInput = nullptr;
        bool m_bAdvancing = false;
        bool m_bNeedsCompaction = false;
    };
} // namespace NorvesLib::Core::Vegetation

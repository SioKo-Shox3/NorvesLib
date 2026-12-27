// 固定ステップの予算に応じて、知覚者ごとに評価する組の区間を配る。
#pragma once

#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Modules::AI::Perception
{
    struct PerceptionBudget
    {
        uint32_t RaysPerStep = 64;           // 1 ステップで配れるレイの本数
        uint32_t GrassSamplesPerStep = 4096; // 1 ステップで配れる草の標本数
        uint32_t PairsPerTurn = 8;           // 知覚者の 1 回の番で配れる組数
    };

    struct PerceptionWorkCost
    {
        uint32_t Rays = 0;
        uint32_t GrassSamples = 0;
    };

    /// PerceptionService が実装する。呼び出し中に同じ配り役を呼び直さないこと。
    class IPerceptionWorkSource
    {
    public:
        virtual ~IPerceptionWorkSource() = default;
        /// 今回の組とその順序を更新の完了まで固定し、組数を返す。
        virtual uint32_t BeginPerceiverUpdate(uint64_t perceiverId) = 0;
        /// 確定した組の費用を返す。pairIndex は 0 以上、組数未満。
        virtual PerceptionWorkCost GetPairCost(uint64_t perceiverId, uint32_t pairIndex) const = 0;
    };

    /// このステップで評価する組の区間 [PairBegin, PairEnd)。
    struct PerceptionWorkItem
    {
        uint64_t PerceiverId = 0;
        uint32_t PairBegin = 0;
        uint32_t PairEnd = 0;
        bool bBeginsUpdate = false;      // 最初の組を含む。空の更新でも真。
        bool bCompletesUpdate = false;   // 最後の組まで配った。空の更新でも真。
        float UpdateDeltaSeconds = 0.0f; // 完了時のみ、前回の完了からの秒数。初回は周期。
    };

    /// GameThread 専用。同じステップで期限を迎えた知覚者は番号順で末尾に並ぶ。
    /// 先頭から順に番を与え、組を配っても未完なら評価位置を保って末尾へ戻す。
    /// 次の組が残り予算に収まらなければ、そのステップを終える。何も配れなかった番は先頭に残す。
    /// 例外として、ステップ全体の予算を超える組が最初の 1 組なら、その組だけを配る。
    class PerceptionScheduler
    {
    public:
        /// 予算が 0 の欄は 1 に丸める。
        void SetBudget(const PerceptionBudget& budget);
        /// 登録・周波数変更に使う範囲を設定する。正の有限値かつ minHz <= maxHz のとき有効。
        void SetUpdateHzRange(float minHz, float maxHz);
        /// 登録済みの番号は無視する。周波数は設定範囲に収め、非有限値・非正値には下限を使う。
        void AddPerceiver(uint64_t perceiverId, float updateHz);
        /// 周期を変更し、次の期限までの残り時間を新しい周期以下に詰める。
        void SetPerceiverUpdateHz(uint64_t perceiverId, float updateHz);
        /// 登録済みの仕事を取り除き、次の Step の期限の判定で直ちに待ち行列の末尾に入れる。
        void RestartPerceiverUpdate(uint64_t perceiverId);
        /// 待機中・進行中の仕事も取り除く。
        void RemovePerceiver(uint64_t perceiverId);
        /// 知覚者と待ち行列を空にし、予算と周波数範囲を保つ。
        void Clear();
        uint32_t GetPerceiverCount() const;
        bool HasPerceiver(uint64_t perceiverId) const;
        /// 1 固定ステップ分の区間で outItems を置き換える。
        void Step(float dt, IPerceptionWorkSource& source, Core::Container::VariableArray<PerceptionWorkItem>& outItems);

    private:
        enum class EUpdateState : uint8_t
        {
            Idle,
            Queued,
            InProgress
        };

        struct Perceiver
        {
            uint64_t Id = 0;
            double PeriodSeconds = 0.0;
            double RemainingSeconds = 0.0;
            double ElapsedSeconds = 0.0;
            uint32_t PairCount = 0;
            uint32_t NextPair = 0;
            EUpdateState State = EUpdateState::Idle;
            bool bHasCompleted = false;
            bool bWarnedOverBudget = false;
        };

        using PerceiverArray = Core::Container::VariableArray<Perceiver>;
        PerceiverArray::size_type LowerBoundIndex(uint64_t perceiverId) const;
        void RemoveQueuedWork(const Perceiver& perceiver);
        double GetPeriodSeconds(float updateHz) const;

        PerceptionBudget m_Budget;
        float m_MinHz = 5.0f;
        float m_MaxHz = 10.0f;
        PerceiverArray m_Perceivers;
        Core::Container::VariableArray<uint64_t> m_Queue;
        PerceiverArray::size_type m_QueueHead = 0;
    };
}

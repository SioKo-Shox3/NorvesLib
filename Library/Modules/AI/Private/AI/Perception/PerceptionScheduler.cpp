// 知覚者ごとに期限をずらし、番を交代しながら各更新の組をステップ予算に割り当てる。
#include "AI/Perception/PerceptionScheduler.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::AI::Perception
{
    PerceptionScheduler::PerceiverArray::size_type PerceptionScheduler::LowerBoundIndex(uint64_t perceiverId) const
    {
        const auto it = std::lower_bound(m_Perceivers.begin(), m_Perceivers.end(), perceiverId,
            [](const Perceiver& perceiver, uint64_t id) { return perceiver.Id < id; });
        return static_cast<PerceiverArray::size_type>(it - m_Perceivers.begin());
    }

    double PerceptionScheduler::GetPeriodSeconds(float updateHz) const
    {
        const float hz = std::isfinite(updateHz) && updateHz > 0.0f
            ? std::clamp(updateHz, m_MinHz, m_MaxHz) : m_MinHz;
        return 1.0 / hz;
    }

    void PerceptionScheduler::SetBudget(const PerceptionBudget& budget)
    {
        m_Budget.RaysPerStep = std::max(1u, budget.RaysPerStep);
        m_Budget.GrassSamplesPerStep = std::max(1u, budget.GrassSamplesPerStep);
        m_Budget.PairsPerTurn = std::max(1u, budget.PairsPerTurn);
    }

    void PerceptionScheduler::SetUpdateHzRange(float minHz, float maxHz)
    {
        if (std::isfinite(minHz) && std::isfinite(maxHz) && minHz > 0.0f && minHz <= maxHz)
        {
            m_MinHz = minHz;
            m_MaxHz = maxHz;
        }
    }

    void PerceptionScheduler::AddPerceiver(uint64_t perceiverId, float updateHz)
    {
        const auto index = LowerBoundIndex(perceiverId);
        if (index < m_Perceivers.size() && m_Perceivers[index].Id == perceiverId)
        {
            return;
        }
        const double phase = static_cast<double>((perceiverId * 0x9E3779B97F4A7C15ull) >> 11) * 0x1.0p-53;
        Perceiver perceiver;
        perceiver.Id = perceiverId;
        perceiver.PeriodSeconds = GetPeriodSeconds(updateHz);
        perceiver.RemainingSeconds = perceiver.PeriodSeconds * phase;
        m_Perceivers.insert(m_Perceivers.begin() + index, perceiver);
    }

    void PerceptionScheduler::SetPerceiverUpdateHz(uint64_t perceiverId, float updateHz)
    {
        const auto index = LowerBoundIndex(perceiverId);
        if (index < m_Perceivers.size() && m_Perceivers[index].Id == perceiverId)
        {
            auto& perceiver = m_Perceivers[index];
            perceiver.PeriodSeconds = GetPeriodSeconds(updateHz);
            perceiver.RemainingSeconds = std::min(perceiver.RemainingSeconds, perceiver.PeriodSeconds);
        }
    }

    void PerceptionScheduler::RemoveQueuedWork(const Perceiver& perceiver)
    {
        if (perceiver.State != EUpdateState::Idle)
        {
            const auto queued = std::find(m_Queue.begin() + m_QueueHead, m_Queue.end(), perceiver.Id);
            if (queued != m_Queue.end())
            {
                m_Queue.erase(queued);
            }
        }
    }

    void PerceptionScheduler::RestartPerceiverUpdate(uint64_t perceiverId)
    {
        const auto index = LowerBoundIndex(perceiverId);
        if (index == m_Perceivers.size() || m_Perceivers[index].Id != perceiverId)
        {
            return;
        }
        auto& perceiver = m_Perceivers[index];
        RemoveQueuedWork(perceiver);
        perceiver.State = EUpdateState::Idle;
        perceiver.PairCount = 0;
        perceiver.NextPair = 0;
        perceiver.RemainingSeconds = 0.0;
    }

    void PerceptionScheduler::RemovePerceiver(uint64_t perceiverId)
    {
        const auto index = LowerBoundIndex(perceiverId);
        if (index == m_Perceivers.size() || m_Perceivers[index].Id != perceiverId)
        {
            return;
        }
        RemoveQueuedWork(m_Perceivers[index]);
        m_Perceivers.erase(m_Perceivers.begin() + index);
    }

    void PerceptionScheduler::Clear()
    {
        m_Perceivers.clear();
        m_Queue.clear();
        m_QueueHead = 0;
    }

    uint32_t PerceptionScheduler::GetPerceiverCount() const
    {
        return static_cast<uint32_t>(m_Perceivers.size());
    }

    bool PerceptionScheduler::HasPerceiver(uint64_t perceiverId) const
    {
        const auto index = LowerBoundIndex(perceiverId);
        return index < m_Perceivers.size() && m_Perceivers[index].Id == perceiverId;
    }

    void PerceptionScheduler::Step(float dt, IPerceptionWorkSource& source, Core::Container::VariableArray<PerceptionWorkItem>& outItems)
    {
        outItems.clear();
        if (!std::isfinite(dt) || dt <= 0.0f)
        {
            return;
        }

        for (auto& perceiver : m_Perceivers)
        {
            perceiver.ElapsedSeconds += dt;
            perceiver.RemainingSeconds -= dt;
            if (perceiver.RemainingSeconds > 0.0)
            {
                continue;
            }
            if (perceiver.State == EUpdateState::Idle)
            {
                m_Queue.push_back(perceiver.Id);
                perceiver.State = EUpdateState::Queued;
            }
            perceiver.RemainingSeconds += perceiver.PeriodSeconds;
            if (perceiver.RemainingSeconds <= 0.0)
            {
                perceiver.RemainingSeconds = perceiver.PeriodSeconds;
            }
        }

        auto remaining = m_Budget;
        bool bTookPair = false;
        while (m_QueueHead < m_Queue.size())
        {
            auto& perceiver = m_Perceivers[LowerBoundIndex(m_Queue[m_QueueHead])];
            if (perceiver.State == EUpdateState::Queued)
            {
                perceiver.PairCount = source.BeginPerceiverUpdate(perceiver.Id);
                perceiver.NextPair = 0;
                perceiver.State = EUpdateState::InProgress;
            }

            const uint32_t begin = perceiver.NextPair;
            bool bEndStep = false;
            while (perceiver.NextPair < perceiver.PairCount && perceiver.NextPair - begin < m_Budget.PairsPerTurn)
            {
                const auto cost = source.GetPairCost(perceiver.Id, perceiver.NextPair);
                if (cost.Rays > remaining.RaysPerStep || cost.GrassSamples > remaining.GrassSamplesPerStep)
                {
                    // まだ何も配っていなければ、残りはステップ全体の予算に等しい。
                    if (!bTookPair)
                    {
                        if (!perceiver.bWarnedOverBudget)
                        {
                            NORVES_LOG_WARNING("AI", "知覚者 %llu の組 %u は予算を超えるため単独で評価します（費用／予算：レイ %u／%u、草の標本 %u／%u）",
                                static_cast<unsigned long long>(perceiver.Id), perceiver.NextPair,
                                cost.Rays, m_Budget.RaysPerStep, cost.GrassSamples, m_Budget.GrassSamplesPerStep);
                            perceiver.bWarnedOverBudget = true;
                        }
                        ++perceiver.NextPair;
                    }
                    bEndStep = true;
                    break;
                }
                remaining.RaysPerStep -= cost.Rays;
                remaining.GrassSamplesPerStep -= cost.GrassSamples;
                ++perceiver.NextPair;
                bTookPair = true;
            }

            if (perceiver.NextPair == begin && begin < perceiver.PairCount)
            {
                break;
            }
            auto& item = outItems.emplace_back();
            item.PerceiverId = perceiver.Id;
            item.PairBegin = begin;
            item.PairEnd = perceiver.NextPair;
            item.bBeginsUpdate = begin == 0;
            item.bCompletesUpdate = perceiver.NextPair == perceiver.PairCount;
            ++m_QueueHead;
            if (item.bCompletesUpdate)
            {
                const double elapsed = perceiver.bHasCompleted ? perceiver.ElapsedSeconds : perceiver.PeriodSeconds;
                item.UpdateDeltaSeconds = static_cast<float>(std::min<double>(elapsed, std::numeric_limits<float>::max()));
                perceiver.ElapsedSeconds = 0.0;
                perceiver.bHasCompleted = true;
                perceiver.State = EUpdateState::Idle;
            }
            else
            {
                m_Queue.push_back(perceiver.Id);
            }

            // 同じステップで何度も積み直す場合も、取り出し済みの件数が残り以上なら詰める。
            if (m_QueueHead >= m_Queue.size() - m_QueueHead)
            {
                m_Queue.erase(m_Queue.begin(), m_Queue.begin() + m_QueueHead);
                m_QueueHead = 0;
            }
            if (bEndStep)
            {
                break;
            }
        }
    }
}

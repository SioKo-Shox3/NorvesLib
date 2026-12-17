// 発生源ごとの最強の刺激を取り、強さと水平方向を同じ時定数でなじませる。
#include "AI/Perception/PlayerHintTracker.h"

#include "AI/Perception/PerceptionTuning.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        bool KeyLess(const PlayerHintCandidate& a, const PlayerHintCandidate& b)
        {
            return a.Kind == b.Kind ? IsPerceptionTargetLess(a.Target, b.Target) : a.Kind < b.Kind;
        }

        bool CandidateLess(const PlayerHintCandidate& a, const PlayerHintCandidate& b)
        {
            if (a.Kind != b.Kind || a.Target != b.Target)
            {
                return KeyLess(a, b);
            }
            if (a.Strength != b.Strength)
            {
                return a.Strength > b.Strength;
            }
            // 同じ源で強さも等しいときは、方向の成分で一意に選ぶ。
            return a.Direction.x == b.Direction.x ? a.Direction.z < b.Direction.z : a.Direction.x < b.Direction.x;
        }

        bool NormalizeHorizontal(Math::Vector3& direction)
        {
            const double length = std::hypot(static_cast<double>(direction.x), static_cast<double>(direction.z));
            if (!std::isfinite(direction.y) || !std::isfinite(length) || length == 0.0)
            {
                return false;
            }
            direction = {static_cast<float>(direction.x / length), 0.0f, static_cast<float>(direction.z / length)};
            return true;
        }

        // 線形補間は反対向きで前の方位に戻るので、方位角の最短の差を補間する。
        // ちょうど反対なら X 軸から Z 軸へ回る向きとする。
        Math::Vector3 InterpolateHorizontalDirection(const Math::Vector3& from, const Math::Vector3& to, float alpha)
        {
            if (alpha >= 1.0f)
            {
                return to;
            }

            const double a0 = std::atan2(static_cast<double>(from.z), static_cast<double>(from.x));
            const double a1 = std::atan2(static_cast<double>(to.z), static_cast<double>(to.x));
            double delta = a1 - a0;
            if (delta > std::numbers::pi)
            {
                delta -= 2.0 * std::numbers::pi;
            }
            else if (delta <= -std::numbers::pi)
            {
                delta += 2.0 * std::numbers::pi;
            }

            const double angle = a0 + alpha * delta;
            return {static_cast<float>(std::cos(angle)), 0.0f, static_cast<float>(std::sin(angle))};
        }
    }

    void PlayerHintTracker::Reset()
    {
        m_Records.clear();
        m_SortedCandidates.clear();
        m_NextRecords.clear();
    }

    void PlayerHintTracker::Update(Core::Container::Span<const PlayerHintCandidate> candidates, float dt, const HintTuning& tuning,
                                   Core::Container::VariableArray<PlayerHintSource>& outTop)
    {
        outTop.clear();
        m_SortedCandidates.clear();
        for (auto candidate : candidates)
        {
            if (std::isfinite(candidate.Strength) && NormalizeHorizontal(candidate.Direction))
            {
                m_SortedCandidates.push_back(candidate);
            }
        }
        std::sort(m_SortedCandidates.begin(), m_SortedCandidates.end(), CandidateLess);
        auto freshEnd = std::unique(m_SortedCandidates.begin(), m_SortedCandidates.end(), [](const auto& a, const auto& b)
        {
            return a.Kind == b.Kind && a.Target == b.Target;
        });

        const float alpha = tuning.SmoothingSeconds <= 0.0f ? 1.0f : -std::expm1(-dt / tuning.SmoothingSeconds);
        m_NextRecords.clear();
        auto old = m_Records.begin();
        auto fresh = m_SortedCandidates.begin();
        while (old != m_Records.end() || fresh != freshEnd)
        {
            PlayerHintCandidate record;
            float targetStrength = 0.0f;
            if (fresh == freshEnd || (old != m_Records.end() && KeyLess(*old, *fresh)))
            {
                record = *old++;
            }
            else
            {
                record = *fresh++;
                targetStrength = record.Strength;
                record.Strength = 0.0f;
                if (old != m_Records.end() && !KeyLess(record, *old))
                {
                    record.Strength = old->Strength;
                    record.Direction = InterpolateHorizontalDirection(old->Direction, record.Direction, alpha);
                    ++old;
                }
            }
            record.Strength = std::lerp(record.Strength, targetStrength, alpha);
            if (record.Strength >= 1.0e-4f)
            {
                m_NextRecords.push_back(record);
            }
        }
        m_Records.swap(m_NextRecords);

        PlayerHintCandidate top[kMaxPlayerHintSamples];
        const auto end = std::partial_sort_copy(m_Records.begin(), m_Records.end(), top, top + kMaxPlayerHintSamples,
            [](const auto& a, const auto& b)
            {
                return a.Strength == b.Strength ? KeyLess(a, b) : a.Strength > b.Strength;
            });
        for (auto it = top; it != end; ++it)
        {
            if (it->Strength < tuning.MinStrength)
            {
                break;
            }
            const double fraction = static_cast<double>(std::min(it->Strength, tuning.StrengthMax)) / tuning.StrengthMax;
            const double level = std::floor(fraction * tuning.StrengthLevels);
            if (level > 0.0)
            {
                const float strength = static_cast<float>(level / tuning.StrengthLevels * tuning.StrengthMax);
                outTop.push_back({it->Kind, it->SourceId, it->Direction, strength});
            }
        }
    }
} // namespace NorvesLib::Modules::AI::Perception

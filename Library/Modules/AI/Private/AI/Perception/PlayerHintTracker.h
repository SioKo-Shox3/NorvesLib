// 音と匂いを発生源ごとに追跡し、平滑化した候補の上位を取り出す。
#pragma once

#include "AI/Perception/PlayerHintSink.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::AI::Perception
{
    struct HintTuning;

    struct PlayerHintCandidate
    {
        EHintKind Kind;
        PerceptionTargetId Target;
        uint64_t SourceId;
        Math::Vector3 Direction;
        float Strength;
    };

    class PlayerHintTracker
    {
    public:
        void Reset();
        void Update(Core::Container::Span<const PlayerHintCandidate> candidates, float dt, const HintTuning& tuning,
                    Core::Container::VariableArray<PlayerHintSource>& outTop);

    private:
        // 記録と今回の候補を種類・対象の昇順で突き合わせ、次の記録を書き込む。
        Core::Container::VariableArray<PlayerHintCandidate> m_Records;
        Core::Container::VariableArray<PlayerHintCandidate> m_SortedCandidates;
        Core::Container::VariableArray<PlayerHintCandidate> m_NextRecords;
    };
} // namespace NorvesLib::Modules::AI::Perception

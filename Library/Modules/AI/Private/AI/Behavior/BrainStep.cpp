// 判断の 1 歩の先頭で、未読込の個体のアーキタイプを読み込む。
#include "AI/Behavior/BrainSystem.h"

namespace NorvesLib::Modules::AI
{
    void BrainSystem::Step(float, const Core::World&, const IPerceptionService&)
    {
        for (auto* state : m_States)
        {
            if (!state->bLoaded && !state->bLoadFailed)
            {
                Load(*state);
            }
        }
    }
} // namespace NorvesLib::Modules::AI

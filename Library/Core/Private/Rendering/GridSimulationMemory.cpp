#include "Rendering/GridSimulationMemory.h"

namespace NorvesLib::Core::Rendering
{
    uint64_t PlanGridSimulationMemory(Container::Span<const GridSimulationMemoryEntry> entries, uint64_t limitBytes,
        Container::Span<GridSimulationMemoryAction> outActions)
    {
        using Action = GridSimulationMemoryAction;
        for (auto& action : outActions)
        {
            action = Action::None;
        }
        if (entries.size() != outActions.size() || entries.size() > GridSimulationMaxDomains)
        {
            return 0u;
        }

        uint64_t used = 0u;
        const auto tryReserve = [&](uint64_t bytes)
        {
            if (limitBytes == 0u || bytes > limitBytes - used)
            {
                return false;
            }
            used += bytes;
            return true;
        };

        // 更新対象を 1 つでも外したら、更新対象外の画像もすべて外す。
        bool bEvictRemaining = false;
        const auto planResidents = [&](bool bWanted)
        {
            uint32_t order[GridSimulationMaxDomains];
            uint32_t count = 0u;
            for (uint32_t i = 0; i < entries.size(); ++i)
            {
                if (!entries[i].bResident || entries[i].bWanted != bWanted)
                {
                    continue;
                }

                // 最後の更新が新しい順に並べ、同じなら後から登録した領域を先にする。
                uint32_t pos = count;
                while (pos > 0 && entries[order[pos - 1]].LastUse <= entries[i].LastUse)
                {
                    order[pos] = order[pos - 1];
                    --pos;
                }
                order[pos] = i;
                ++count;
            }

            for (uint32_t pos = 0; pos < count; ++pos)
            {
                const uint32_t i = order[pos];
                if (!bEvictRemaining && tryReserve(entries[i].Bytes))
                {
                    outActions[i] = Action::Keep;
                }
                else
                {
                    bEvictRemaining = true;
                    outActions[i] = Action::Evict;
                }
            }
        };

        // 更新中の画像を先に残すので、新しい領域のために外れるのは休止中の画像だけ。
        planResidents(true);
        for (uint32_t i = 0; i < entries.size(); ++i)
        {
            if (!entries[i].bResident && entries[i].bWanted)
            {
                outActions[i] = tryReserve(entries[i].Bytes) ? Action::Create : Action::Refuse;
            }
        }
        // 作れない分は合計に含めないので、そのために休止中の画像を外すことはない。
        planResidents(false);
        return used;
    }
} // 名前空間 NorvesLib::Core::Rendering

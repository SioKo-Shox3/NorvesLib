#include "Random/RandomHash.h"

#include "Math/Vector3.h"

namespace NorvesLib::Random
{
    uint32_t NvHashPosition(const Math::Vector3& position, float cellSize, uint32_t seed)
    {
        const NvInt3 cell
        {
            NvFloorToCell(position.x, cellSize),
            NvFloorToCell(position.y, cellSize),
            NvFloorToCell(position.z, cellSize)
        };
        return NvHashCell(cell, seed);
    }
} // namespace NorvesLib::Random

#include "Random/RandomHash.h"

#include "Math/Vector3.h"

#include <cmath>

namespace NorvesLib::Random
{
    uint32_t NvHashPosition(const Math::Vector3& position, float cellSize, uint32_t seed)
    {
        const NvInt3 cell
        {
            int32_t(std::floor(position.x / cellSize)),
            int32_t(std::floor(position.y / cellSize)),
            int32_t(std::floor(position.z / cellSize))
        };
        return NvHashCell(cell, seed);
    }
} // namespace NorvesLib::Random

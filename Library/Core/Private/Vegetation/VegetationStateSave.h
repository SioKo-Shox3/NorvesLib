// 保存データを検査する間は、時計と植生に反映する値をここにまとめて持つ。
#pragma once

#include "Vegetation/VegetationState.h"
#include "Container/Map.h"

namespace NorvesLib::Core::Vegetation
{
    namespace Simulation
    {
        struct SaveReader;
    }

    struct VegetationState::SavedState
    {
        struct SavedInput
        {
            VegetationInput Current;
            bool bHasInitial = false;
        };

        struct SavedChunk
        {
            VegetationChunkCoord Coord;
            uint64_t LastStep;
            Container::Map<Container::AnsiString, SavedInput> Inputs;
            VegetationPlane Ratios[VegetationKindCount];
            ProtectionPlane Freeze;
        };

        WorldSimulationClockState Clock;
        float ChunkSizeMeters;
        uint32_t CellsPerSide;
        uint64_t BakedAssetHash;
        Container::UnorderedMap<uint64_t, SavedChunk> Chunks;

        bool ReadChunk(Simulation::SaveReader& reader, SavedChunk& chunk) const noexcept;
    };
} // namespace NorvesLib::Core::Vegetation

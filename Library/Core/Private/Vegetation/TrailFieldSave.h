// 時計を戻す前に踏み跡を検査し、復元中は付け外しの状態と比較用の値を保持する。
#pragma once

#include "Vegetation/TrailField.h"

namespace NorvesLib::Core::Vegetation
{
    struct TrailField::SavedState
    {
        struct Delay
        {
            DetachedChunk Chunk;
            bool bReattach = false;
        };

        float ChunkSizeMeters;
        uint32_t CellsPerSide;
        uint64_t BakedAssetHash;
        decltype(m_Chunks) Chunks;
        decltype(m_Today) Today;
        Container::VariableArray<Delay> Delays;
    };
} // namespace NorvesLib::Core::Vegetation

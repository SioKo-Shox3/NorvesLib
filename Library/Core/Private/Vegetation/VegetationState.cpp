#include "Vegetation/VegetationState.h"

#include "Logging/LogMacros.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        uint64_t MakeChunkKey(VegetationChunkCoord coord) noexcept
        {
            return (static_cast<uint64_t>(static_cast<uint32_t>(coord.X)) << 32) |
                   static_cast<uint32_t>(coord.Z);
        }

        bool SameBits(float a, float b) noexcept
        {
            return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
        }

        bool SamePlane(const VegetationPlane& a, const VegetationPlane& b) noexcept
        {
            const size_t count = (std::max)(a.Cells.size(), b.Cells.size());
            if (count == 0)
            {
                return SameBits(a.Uniform, b.Uniform);
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (!SameBits(a.Get(i), b.Get(i)))
                {
                    return false;
                }
            }
            return true;
        }

        bool SameInput(const VegetationInput& a, const VegetationInput& b) noexcept
        {
            for (uint32_t k = 0; k < VegetationKindCount; ++k)
            {
                if (!SamePlane(a.Planes[k], b.Planes[k]))
                {
                    return false;
                }
            }
            return true;
        }

        void Compact(VegetationPlane& plane) noexcept
        {
            if (plane.Cells.empty())
            {
                return;
            }
            const float first = plane.Cells.front();
            for (float value : plane.Cells)
            {
                if (!SameBits(first, value))
                {
                    return;
                }
            }
            plane = VegetationPlane{first, {}};
        }

        VegetationInput CompactInput(VegetationInput input) noexcept
        {
            for (VegetationPlane& plane : input.Planes)
            {
                Compact(plane);
            }
            return input;
        }

        void Multiply(VegetationPlane& product, const VegetationPlane& factor) noexcept
        {
            if (product.Cells.empty() && factor.Cells.empty())
            {
                product.Uniform *= factor.Uniform;
                return;
            }
            if (product.Cells.empty())
            {
                product.Cells.assign(factor.Cells.size(), product.Uniform);
            }
            for (size_t i = 0; i < product.Cells.size(); ++i)
            {
                product.Cells[i] *= factor.Get(i);
            }
            Compact(product);
        }

        float ApproachCell(float current, float target, float coefficient) noexcept
        {
            return current + (target - current) * coefficient;
        }

        bool IsRatio(float value) noexcept
        {
            return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
        }
    } // namespace

    bool VegetationState::Chunk::IsSettled() const noexcept
    {
        for (const Layer& layer : Layers)
        {
            if (!layer.bSettled)
            {
                return false;
            }
        }
        return true;
    }

    bool VegetationState::Chunk::HasDifference() const noexcept
    {
        if (!IsSettled())
        {
            return true;
        }
        for (const auto& [id, record] : Inputs)
        {
            if (!SameInput(record.Current, record.Initial))
            {
                return true;
            }
        }
        return false;
    }

    bool VegetationState::SetConfig(const VegetationStateConfig& config) noexcept
    {
        if (m_bInSource || !m_Chunks.empty() ||
            !std::isfinite(config.ChunkSizeMeters) || config.ChunkSizeMeters <= 0.0f ||
            !std::isfinite(config.CellSizeMeters) || config.CellSizeMeters <= 0.0f ||
            !std::isfinite(config.SettleThreshold) || config.SettleThreshold <= 0.0f)
        {
            return false;
        }
        for (double days : config.TimeConstantDays)
        {
            if (!std::isfinite(days) || days <= 0.0)
            {
                return false;
            }
        }
        const double side = static_cast<double>(config.ChunkSizeMeters) / config.CellSizeMeters;
        if (side < 1.0 || side > 256.0 || std::floor(side) != side)
        {
            return false;
        }

        m_Config = config;
        m_CellsPerSide = static_cast<uint32_t>(side);
        m_CoefficientDays = 0.0;
        ++m_Generation;
        return true;
    }

    bool VegetationState::Reset(uint64_t stepIndex) noexcept
    {
        if (m_bInSource)
        {
            return false;
        }
        m_Active.clear();
        m_Chunks.clear();
        m_Detached.clear();
        m_StepIndex = stepIndex;
        ++m_Generation;
        return true;
    }

    VegetationInputId VegetationState::RegisterInput(const Container::AnsiString& name) noexcept
    {
        if (m_bInSource || name.empty() || name.find('\0') != Container::AnsiString::npos)
        {
            return 0;
        }
        auto it = m_Channels.begin();
        while (it != m_Channels.end() && it->Name < name)
        {
            ++it;
        }
        if (it != m_Channels.end() && it->Name == name)
        {
            return it->Id;
        }
        const VegetationInputId id = m_NextId++;
        m_Channels.insert(it, Channel{name, id});
        return id;
    }

    VegetationState::Channel* VegetationState::FindChannel(VegetationInputId id) noexcept
    {
        for (Channel& channel : m_Channels)
        {
            if (channel.Id == id)
            {
                return &channel;
            }
        }
        return nullptr;
    }

    bool VegetationState::SetInputSource(VegetationInputId id, IVegetationInputSource* pSource) noexcept
    {
        Channel* channel = FindChannel(id);
        if (m_bInSource || !channel)
        {
            return false;
        }
        if (channel->pSource != pSource)
        {
            CatchUpAllDetached();
            channel->pSource = pSource;
        }
        return true;
    }

    bool VegetationState::UnregisterInput(VegetationInputId id) noexcept
    {
        Channel* channel = FindChannel(id);
        if (m_bInSource || !channel)
        {
            return false;
        }

        // 借用先がある口には、追いつく途中で初めて値が入ることもある。
        for (auto& [key, detached] : m_Detached)
        {
            if (channel->pSource || !IsCurrentInput(id, detached.Coord, {}))
            {
                CatchUp(detached);
            }
        }
        m_Channels.erase(m_Channels.begin() + (channel - m_Channels.data()));
        for (auto& [key, chunk] : m_Chunks)
        {
            if (chunk.Inputs.erase(id) != 0)
            {
                RebuildTargets(chunk);
            }
        }
        return true;
    }

    bool VegetationState::IsValidInput(const VegetationInput& input) const noexcept
    {
        for (const VegetationPlane& plane : input.Planes)
        {
            if (plane.Cells.empty())
            {
                if (!IsRatio(plane.Uniform))
                {
                    return false;
                }
            }
            else if (plane.Cells.size() != m_CellsPerSide * m_CellsPerSide ||
                     !std::all_of(plane.Cells.begin(), plane.Cells.end(), IsRatio))
            {
                return false;
            }
        }
        return true;
    }

    const VegetationState::InputRecord* VegetationState::FindInput(VegetationInputId id,
                                                                   VegetationChunkCoord coord) const noexcept
    {
        const Chunk* chunk = FindChunk(coord);
        if (!chunk)
        {
            return nullptr;
        }
        const auto it = chunk->Inputs.find(id);
        return it == chunk->Inputs.end() ? nullptr : &it->second;
    }

    bool VegetationState::IsCurrentInput(VegetationInputId id, VegetationChunkCoord coord,
                                         const VegetationInput& input) const noexcept
    {
        const InputRecord* record = FindInput(id, coord);
        return record ? SameInput(record->Current, input) : SameInput({}, input);
    }

    bool VegetationState::SetInput(VegetationInputId id, VegetationChunkCoord coord,
                                   const VegetationInput& input) noexcept
    {
        const Channel* channel = FindChannel(id);
        if (m_bInSource || !channel || !IsValidInput(input))
        {
            return false;
        }

        // 外れた間にこの口自身が変わる場合は、古い記録と同じ値でも今の入力を確かめる。
        if (channel->pSource)
        {
            CatchUpChunk(coord);
        }
        if (IsCurrentInput(id, coord, input))
        {
            return true;
        }
        if (!channel->pSource)
        {
            CatchUpChunk(coord);
        }
        Chunk& chunk = m_Chunks[MakeChunkKey(coord)];
        chunk.Coord = coord;
        chunk.Inputs[id].Current = CompactInput(input);
        RebuildTargets(chunk);
        return true;
    }

    bool VegetationState::ClearInput(VegetationInputId id, VegetationChunkCoord coord) noexcept
    {
        return SetInput(id, coord, {});
    }

    bool VegetationState::SetInitialInput(VegetationInputId id, VegetationChunkCoord coord,
                                          const VegetationInput& input) noexcept
    {
        if (m_bInSource || !FindChannel(id) || !IsValidInput(input))
        {
            return false;
        }

        const InputRecord* previous = FindInput(id, coord);
        if (previous ? SameInput(previous->Initial, input) : SameInput({}, input))
        {
            return true;
        }

        Chunk& chunk = m_Chunks[MakeChunkKey(coord)];
        chunk.Coord = coord;
        const bool bHasDifference = chunk.HasDifference();
        auto [it, bInserted] = chunk.Inputs.try_emplace(id);
        InputRecord& record = it->second;
        record.Initial = CompactInput(input);
        if (bHasDifference && !bInserted)
        {
            // 復元などですでに経過がある口は、始まりの控えだけを更新する。
            return true;
        }

        record.Current = CompactInput(input);
        if (bHasDifference)
        {
            // 近づく式は今と目標について線形なので、初めから掛かっていた分を後から掛けられる。
            for (uint32_t k = 0; k < VegetationKindCount; ++k)
            {
                Layer& layer = chunk.Layers[k];
                VegetationPlane scaled = layer.Ratio;
                Multiply(scaled, input.Planes[k]);
                if (!SamePlane(scaled, layer.Ratio))
                {
                    layer.Ratio = std::move(scaled);
                    MarkChanged(layer, k);
                }
            }
        }
        RebuildTargets(chunk, !bHasDifference);
        return true;
    }

    void VegetationState::RebuildTargets(Chunk& chunk, bool bStartSettled) noexcept
    {
        for (uint32_t k = 0; k < VegetationKindCount; ++k)
        {
            Layer& layer = chunk.Layers[k];
            VegetationPlane target;
            // 浮動小数点の積は順序で丸めが変わるため、登録順やハッシュ表の順を使わない。
            for (const Channel& channel : m_Channels)
            {
                const auto it = chunk.Inputs.find(channel.Id);
                if (it != chunk.Inputs.end())
                {
                    Multiply(target, it->second.Current.Planes[k]);
                }
            }

            const bool bEqual = SamePlane(layer.Ratio, target);
            layer.bSettled = bStartSettled || bEqual;
            if (bStartSettled && !bEqual)
            {
                layer.Ratio = std::move(target);
                MarkChanged(layer, k);
            }
            layer.Target = layer.bSettled ? VegetationPlane{} : std::move(target);
        }

        if (chunk.IsSettled() || !IsAttached(chunk.Coord))
        {
            m_Active.erase(&chunk);
        }
        else
        {
            m_Active.insert(&chunk);
        }
    }

    void VegetationState::MarkChanged(Layer& layer, uint32_t kind) noexcept
    {
        layer.Revision = ++m_Revision;
        m_Latest[kind] = layer.Revision;
    }

    void VegetationState::Approach(Chunk& chunk) noexcept
    {
        // 時計の刻みは固定。外れている間も追いつき用に同じ係数を保持する。
        if (m_CoefficientDays != m_StepDays)
        {
            m_CoefficientDays = m_StepDays;
            for (uint32_t k = 0; k < VegetationKindCount; ++k)
            {
                m_Coefficients[k] = static_cast<float>(-std::expm1(-m_StepDays / m_Config.TimeConstantDays[k]));
            }
        }

        for (uint32_t k = 0; k < VegetationKindCount; ++k)
        {
            Layer& layer = chunk.Layers[k];
            if (layer.bSettled)
            {
                continue;
            }

            VegetationPlane& ratio = layer.Ratio;
            if (ratio.Cells.empty() && !layer.Target.Cells.empty())
            {
                ratio.Cells.assign(layer.Target.Cells.size(), ratio.Uniform);
            }
            const bool bUniform = ratio.Cells.empty();
            const size_t count = bUniform ? 1 : ratio.Cells.size();
            float maxChange = 0.0f;
            bool bChanged = false;
            bool bTargetDiffers = false;
            bool bAtTarget = true;
            for (size_t i = 0; i < count; ++i)
            {
                float& current = bUniform ? ratio.Uniform : ratio.Cells[i];
                const float target = layer.Target.Get(i);
                const float next = ApproachCell(current, target, m_Coefficients[k]);
                maxChange = (std::max)(maxChange, std::abs(next - current));
                bChanged |= !SameBits(current, next);
                bTargetDiffers |= !SameBits(current, target);
                bAtTarget &= SameBits(next, target);
                current = next;
            }
            if (maxChange < m_Config.SettleThreshold || bAtTarget)
            {
                // 版は途中の計算値ではなく、固定後の値を刻みの前と比べて決める。
                ratio = std::move(layer.Target);
                layer.bSettled = true;
                bChanged = bTargetDiffers;
            }
            else
            {
                Compact(ratio);
            }
            if (bChanged)
            {
                MarkChanged(layer, k);
            }
        }
    }

    void VegetationState::OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept
    {
        if (m_bInSource || phase != WorldSimulationPhase::VegetationApproach)
        {
            return;
        }
        if (m_StepIndex == UINT64_MAX || step.StepIndex != m_StepIndex + 1)
        {
            NORVES_LOG_ERROR("VegetationState", "刻みの番号が連続していないため植生を初期化します。previous=%llu step=%llu",
                             static_cast<unsigned long long>(m_StepIndex),
                             static_cast<unsigned long long>(step.StepIndex));
            Reset(step.StepIndex);
            return;
        }

        m_StepDays = step.StepDays;
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            Chunk& chunk = **it;
            Approach(chunk);
            if (chunk.IsSettled())
            {
                it = m_Active.erase(it);
            }
            else
            {
                ++it;
            }
        }
        m_StepIndex = step.StepIndex;
    }

    bool VegetationState::DetachChunk(VegetationChunkCoord coord) noexcept
    {
        if (m_bInSource)
        {
            return false;
        }
        const uint64_t key = MakeChunkKey(coord);
        m_Detached.try_emplace(key, DetachedChunk{coord, m_StepIndex});
        const auto it = m_Chunks.find(key);
        if (it != m_Chunks.end())
        {
            m_Active.erase(&it->second);
        }
        return true;
    }

    bool VegetationState::AttachChunk(VegetationChunkCoord coord) noexcept
    {
        if (!CatchUpChunk(coord))
        {
            return false;
        }
        const uint64_t key = MakeChunkKey(coord);
        m_Detached.erase(key);
        const auto it = m_Chunks.find(key);
        if (it != m_Chunks.end() && !it->second.IsSettled())
        {
            m_Active.insert(&it->second);
        }
        return true;
    }

    bool VegetationState::CatchUpChunk(VegetationChunkCoord coord) noexcept
    {
        if (m_bInSource)
        {
            return false;
        }
        const auto it = m_Detached.find(MakeChunkKey(coord));
        if (it != m_Detached.end())
        {
            CatchUp(it->second);
        }
        return true;
    }

    bool VegetationState::CatchUpRange(float minX, float minZ, float maxX, float maxZ) noexcept
    {
        if (m_bInSource || !std::isfinite(minX) || !std::isfinite(minZ) ||
            !std::isfinite(maxX) || !std::isfinite(maxZ) || minX > maxX || minZ > maxZ)
        {
            return false;
        }
        const double size = m_Config.ChunkSizeMeters;
        const double firstX = std::floor(minX / size);
        const double firstZ = std::floor(minZ / size);
        const double lastX = std::floor(maxX / size);
        const double lastZ = std::floor(maxZ / size);
        for (auto& [key, detached] : m_Detached)
        {
            const VegetationChunkCoord coord = detached.Coord;
            if (firstX <= coord.X && coord.X <= lastX && firstZ <= coord.Z && coord.Z <= lastZ)
            {
                CatchUp(detached);
            }
        }
        return true;
    }

    void VegetationState::CatchUpAllDetached() noexcept
    {
        for (auto& [key, detached] : m_Detached)
        {
            CatchUp(detached);
        }
    }

    void VegetationState::CatchUp(DetachedChunk& detached) noexcept
    {
        const VegetationChunkCoord coord = detached.Coord;
        const uint64_t key = MakeChunkKey(coord);
        auto it = m_Chunks.find(key);
        Chunk* chunk = it == m_Chunks.end() ? nullptr : &it->second;
        m_bInSource = true;
        while (detached.LastStep < m_StepIndex)
        {
            if (!chunk || chunk->IsSettled())
            {
                uint64_t through = m_StepIndex;
                for (const Channel& channel : m_Channels)
                {
                    if (channel.pSource)
                    {
                        through = (std::min)(through, channel.pSource->GetConstantThrough(coord, detached.LastStep));
                    }
                }
                if (through > detached.LastStep)
                {
                    detached.LastStep = through;
                    if (through == m_StepIndex)
                    {
                        break;
                    }
                }
            }

            const uint64_t next = detached.LastStep + 1;
            bool bChanged = false;
            for (const Channel& channel : m_Channels)
            {
                if (!channel.pSource)
                {
                    continue;
                }
                VegetationInput input;
                if (!channel.pSource->GetInputForStep(coord, next, input))
                {
                    continue;
                }
                if (!IsValidInput(input))
                {
                    NORVES_LOG_ERROR("VegetationState", "追いつき中の入力が不正なため前の値を使います。id=%llu step=%llu",
                                     static_cast<unsigned long long>(channel.Id),
                                     static_cast<unsigned long long>(next));
                    continue;
                }
                if (!IsCurrentInput(channel.Id, coord, input))
                {
                    if (!chunk)
                    {
                        chunk = &m_Chunks[key];
                        chunk->Coord = coord;
                    }
                    chunk->Inputs[channel.Id].Current = CompactInput(std::move(input));
                    bChanged = true;
                }
            }
            if (bChanged)
            {
                RebuildTargets(*chunk);
            }
            if (chunk && !chunk->IsSettled())
            {
                Approach(*chunk);
            }
            detached.LastStep = next;
        }
        m_bInSource = false;
    }

    const VegetationState::Chunk* VegetationState::FindChunk(VegetationChunkCoord coord) const noexcept
    {
        const auto it = m_Chunks.find(MakeChunkKey(coord));
        return it == m_Chunks.end() ? nullptr : &it->second;
    }

    const VegetationState::Layer* VegetationState::FindLayer(VegetationChunkCoord coord, VegetationKind kind) const noexcept
    {
        const Chunk* chunk = FindChunk(coord);
        return chunk && kind < VegetationKind::Count ? &chunk->Layers[static_cast<uint32_t>(kind)] : nullptr;
    }

    bool VegetationState::HasDifference(VegetationChunkCoord coord) const noexcept
    {
        const Chunk* chunk = FindChunk(coord);
        return chunk && chunk->HasDifference();
    }

    bool VegetationState::IsAttached(VegetationChunkCoord coord) const noexcept
    {
        return !m_Detached.contains(MakeChunkKey(coord));
    }

    uint64_t VegetationState::GetLastStepIndex(VegetationChunkCoord coord) const noexcept
    {
        const auto it = m_Detached.find(MakeChunkKey(coord));
        return it == m_Detached.end() ? m_StepIndex : it->second.LastStep;
    }

    float VegetationState::GetRatio(float x, float z, VegetationKind kind) const noexcept
    {
        if (!std::isfinite(x) || !std::isfinite(z))
        {
            return 1.0f;
        }
        const double size = m_Config.ChunkSizeMeters;
        const double chunkX = std::floor(x / size);
        const double chunkZ = std::floor(z / size);
        if (chunkX < INT32_MIN || chunkX > INT32_MAX || chunkZ < INT32_MIN || chunkZ > INT32_MAX)
        {
            return 1.0f;
        }
        const VegetationChunkCoord coord{static_cast<int32_t>(chunkX), static_cast<int32_t>(chunkZ)};
        const Layer* layer = FindLayer(coord, kind);
        if (!layer)
        {
            return 1.0f;
        }

        // ごく小さい負座標では、原点を引いた値が辺の長さまで丸まることがある。
        const auto cell = [this, size](double position, double origin)
        {
            const double index = std::floor((position - origin * size) / m_Config.CellSizeMeters);
            return static_cast<uint32_t>(std::clamp(index, 0.0, static_cast<double>(m_CellsPerSide - 1)));
        };
        return layer->Ratio.Get(cell(z, chunkZ) * m_CellsPerSide + cell(x, chunkX));
    }

    bool VegetationState::CopyRatios(VegetationChunkCoord coord, VegetationKind kind,
                                     Container::VariableArray<float>& outCells) const noexcept
    {
        if (kind >= VegetationKind::Count)
        {
            return false;
        }
        const Layer* layer = FindLayer(coord, kind);
        if (!layer || layer->Ratio.Cells.empty())
        {
            outCells.assign(m_CellsPerSide * m_CellsPerSide, layer ? layer->Ratio.Uniform : 1.0f);
        }
        else
        {
            outCells = layer->Ratio.Cells;
        }
        return true;
    }

    bool VegetationState::TryGetUniformRatio(VegetationChunkCoord coord, VegetationKind kind,
                                             float& outRatio) const noexcept
    {
        const Layer* layer = FindLayer(coord, kind);
        if (kind >= VegetationKind::Count || (layer && !layer->Ratio.Cells.empty()))
        {
            return false;
        }
        outRatio = layer ? layer->Ratio.Uniform : 1.0f;
        return true;
    }

    uint64_t VegetationState::GetRevision(VegetationChunkCoord coord, VegetationKind kind) const noexcept
    {
        const Layer* layer = FindLayer(coord, kind);
        return layer ? layer->Revision : 0;
    }

    bool VegetationState::CollectChanges(VegetationKind kind, VegetationChangeCursor& cursor,
                                         Container::VariableArray<VegetationChunkCoord>& outChunks) const noexcept
    {
        outChunks.clear();
        if (kind >= VegetationKind::Count)
        {
            return false;
        }
        const uint32_t k = static_cast<uint32_t>(kind);
        if (cursor.Generation != m_Generation || cursor.Kind != kind)
        {
            cursor = {m_Generation, m_Latest[k], kind};
            return true;
        }
        if (cursor.Revision == m_Latest[k])
        {
            return false;
        }
        for (const auto& [key, chunk] : m_Chunks)
        {
            if (chunk.Layers[k].Revision > cursor.Revision)
            {
                outChunks.push_back(chunk.Coord);
            }
        }
        std::sort(outChunks.begin(), outChunks.end(), [](VegetationChunkCoord a, VegetationChunkCoord b)
        {
            return a.Z == b.Z ? a.X < b.X : a.Z < b.Z;
        });
        cursor.Revision = m_Latest[k];
        return false;
    }
} // namespace NorvesLib::Core::Vegetation

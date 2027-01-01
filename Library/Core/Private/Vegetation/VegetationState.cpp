#include "Vegetation/VegetationState.h"

#include "SimulationChunk.h"
#include "SimulationSave.h"
#include "VegetationStateSave.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    using Simulation::Bytes;
    using Simulation::Compact;
    using Simulation::CoordLess;
    using Simulation::IsRatio;
    using Simulation::MakeChunkKey;
    using Simulation::SameBits;
    using Simulation::SaveReader;
    using Simulation::Write;
    using Simulation::WritePlane;

    namespace
    {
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

        // NVVS 版 2。個数と名前の長さは 32 ビット。
        // 各入力の名前の直後に、始まりの値の有無を 1 バイトで記す（なしは 0、受領済み・復元後の待機中は 1）。
        // 最後に進めた刻みが保存時の刻みより前なら、3 種別の割合の後に凍結の強さを記す。
        constexpr uint32_t SaveVersion = 2;
    }

    bool VegetationState::SavedState::ReadChunk(SaveReader& reader, SavedChunk& chunk) const noexcept
    {
        const uint32_t cellCount = CellsPerSide * CellsPerSide;
        uint32_t count;
        if (!reader.Read(chunk.Coord.X) || !reader.Read(chunk.Coord.Z) || !reader.Read(chunk.LastStep) ||
            chunk.LastStep > Clock.StepIndex || !reader.Read(count))
        {
            return false;
        }
        // 個数分を先に確保せず、名前と面を読めた分だけ保持する。
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t length;
            if (!reader.Read(length) || length == 0 || length > reader.Remaining())
            {
                return false;
            }
            Container::AnsiString name;
            name.append(reinterpret_cast<const char*>(reader.Data.data() + reader.Offset), length);
            reader.Offset += length;
            if (name.find('\0') != Container::AnsiString::npos)
            {
                return false;
            }
            auto [it, bInserted] = chunk.Inputs.try_emplace(std::move(name));
            if (!bInserted || !reader.ReadFlag(it->second.bHasInitial))
            {
                return false;
            }
            for (auto& plane : it->second.Current.Planes)
            {
                if (!reader.ReadPlane(plane, cellCount))
                {
                    return false;
                }
            }
        }
        for (auto& plane : chunk.Ratios)
        {
            if (!reader.ReadPlane(plane, cellCount))
            {
                return false;
            }
        }
        return chunk.LastStep == Clock.StepIndex || reader.ReadPlane(chunk.Freeze, cellCount);
    }

    bool VegetationState::Chunk::NeedsStep() const noexcept
    {
        for (const Layer& layer : Layers)
        {
            if (!layer.bSettled && !layer.bStopped)
            {
                return true;
            }
        }
        return false;
    }

    bool VegetationState::Chunk::HasDifference() const noexcept
    {
        // 入力が始まりの値に戻っても、凍結で目標と異なる割合が残ることがある。
        for (const Layer& layer : Layers)
        {
            if (!layer.bSettled)
            {
                return true;
            }
        }
        for (const auto& [id, record] : Inputs)
        {
            if (record.InitialState == InitialInputState::Pending || !SameInput(record.Current, record.Initial))
            {
                return true;
            }
        }
        return false;
    }

    void VegetationState::SetProtectionMap(const ProtectionMap* pMap) noexcept
    {
        // 同じアドレスに同じ版の別の地図が作られることもある。
        m_pProtectionMap = pMap;
        m_bProtectionMapChanged = true;
    }

    void VegetationState::CaptureProtection() noexcept
    {
        const uint64_t revision = m_pProtectionMap ? m_pProtectionMap->GetRevision() : 0;
        if (!m_bProtectionMapChanged && revision == m_ProtectionRevision)
        {
            return;
        }

        m_NextProtection = m_pProtectionMap ? m_pProtectionMap->CaptureSnapshot() : ProtectionSnapshot{};
        m_bHasNextProtection = true;
        m_ProtectionRevision = revision;
        m_bProtectionMapChanged = false;
    }

    void VegetationState::PrepareStep(bool bStepDaysChanged) noexcept
    {
        // TrailDeposit に登録していない場合は、この段の始めに保護を写す。
        if (!m_bCapturedAtDeposit)
        {
            CaptureProtection();
        }
        m_bCapturedAtDeposit = false;
        const bool bProtectionChanged = m_bHasNextProtection;
        if (!bProtectionChanged && !bStepDaysChanged)
        {
            return;
        }

        Container::VariableArray<ProtectionBounds> ranges;
        if (bProtectionChanged)
        {
            ranges = m_Protection.GetChangedBounds(m_NextProtection);
            for (auto& bounds : ranges)
            {
                bounds = Simulation::GetChunkRange(bounds, m_Config.ChunkSizeMeters, m_Config.CellSizeMeters);
            }
        }

        // 今の刻みまでの遅れは、係数と保護を切り替える前に埋める。
        if (bStepDaysChanged)
        {
            CatchUpAllDetached();
        }
        else
        {
            for (auto& [key, detached] : m_Detached)
            {
                if (Simulation::OverlapsChunk(ranges, detached.Coord))
                {
                    CatchUp(detached, m_StepIndex);
                }
            }
        }
        if (bProtectionChanged)
        {
            m_Protection = std::exchange(m_NextProtection, {});
            m_bHasNextProtection = false;
        }

        // 追いつく途中で初めて記録ができたチャンクも含める。
        for (auto& [key, chunk] : m_Chunks)
        {
            const bool bAffected = Simulation::OverlapsChunk(ranges, chunk.Coord);
            if (bAffected)
            {
                m_FreezeByChunk.erase(key);
            }
            if (bAffected || bStepDaysChanged)
            {
                ResumeChunk(chunk);
            }
        }
    }

    void VegetationState::ResumeChunk(Chunk& chunk) noexcept
    {
        for (Layer& layer : chunk.Layers)
        {
            layer.bStopped = false;
        }
        if (chunk.NeedsStep() && IsAttached(chunk.Coord))
        {
            m_Active.insert(&chunk);
        }
    }

    bool VegetationState::SetConfig(const VegetationStateConfig& config) noexcept
    {
        if (m_bInSource || !m_Chunks.empty() || !m_Detached.empty() ||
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
        // 刻みの日数が同じでも、新しい時定数で係数を計算し直す。
        const double days = m_CoefficientDays;
        m_CoefficientDays = 0.0;
        SetStepDays(days);
        m_Revisions.clear();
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
        m_FreezeByChunk.clear();
        m_Protection = {};
        m_NextProtection = {};
        m_bHasNextProtection = false;
        m_bCapturedAtDeposit = false;
        m_ProtectionRevision = 0;
        m_bProtectionMapChanged = true;
        m_Chunks.clear();
        m_Revisions.clear();
        m_CoefficientDays = 0.0;
        m_Detached.clear();
        m_StepIndex = stepIndex;
        ++m_Generation;
        return true;
    }

    bool VegetationState::SetBakedAssetHash(uint64_t hash) noexcept
    {
        if (m_bInSource)
        {
            return false;
        }
        if (hash != m_BakedAssetHash)
        {
            for (const auto& [key, chunk] : m_Chunks)
            {
                if (chunk.HasDifference())
                {
                    NORVES_LOG_WARNING("VegetationState", "焼いた資産が変わったため植生の差を破棄します。");
                    break;
                }
            }
            Reset(m_StepIndex);
            m_BakedAssetHash = hash;
        }
        return true;
    }

    bool VegetationState::Serialize(const WorldSimulationClockState& clock, Bytes& outBytes) const noexcept
    {
        if (clock.StepIndex != m_StepIndex)
        {
            return false;
        }
        Container::VariableArray<VegetationChunkCoord> coords;
        for (const auto& [key, chunk] : m_Chunks)
        {
            if (chunk.HasDifference())
            {
                coords.push_back(chunk.Coord);
            }
        }

        // 記録がない座標でも、外れていた間に入力が変わり得るなら追いつきの起点を残す。
        m_bInSource = true;
        for (const auto& [key, detached] : m_Detached)
        {
            if (detached.LastStep < m_StepIndex && !HasDifference(detached.Coord) &&
                ConstantThrough(detached) < m_StepIndex)
            {
                coords.push_back(detached.Coord);
            }
        }
        m_bInSource = false;
        if (coords.size() > UINT32_MAX)
        {
            return false;
        }
        std::sort(coords.begin(), coords.end(), CoordLess<VegetationChunkCoord>);

        Bytes bytes{'N', 'V', 'V', 'S'};
        Write(bytes, SaveVersion);
        Write(bytes, clock.StepMicroseconds);
        Write(bytes, clock.StepIndex);
        Write(bytes, clock.RemainderMicroseconds);
        Write(bytes, m_Config.ChunkSizeMeters);
        Write(bytes, m_CellsPerSide);
        Write(bytes, m_BakedAssetHash);
        Write(bytes, m_StepIndex);
        Write(bytes, static_cast<uint32_t>(coords.size()));
        for (const auto coord : coords)
        {
            const Chunk* chunk = FindChunk(coord);
            const size_t count = chunk ? chunk->Inputs.size() : 0;
            if (count > UINT32_MAX)
            {
                return false;
            }
            Write(bytes, coord.X);
            Write(bytes, coord.Z);
            const uint64_t lastStep = GetLastStepIndex(coord);
            Write(bytes, lastStep);
            Write(bytes, static_cast<uint32_t>(count));
            // 外した時点の入力も 1 を含めて保存し、復元後に今の入力で過去を計算し直さずに済むようにする。
            if (chunk)
            {
                for (const Channel& channel : m_Channels)
                {
                    const auto it = chunk->Inputs.find(channel.Id);
                    if (it == chunk->Inputs.end())
                    {
                        continue;
                    }
                    if (channel.Name.size() > UINT32_MAX)
                    {
                        return false;
                    }
                    Write(bytes, static_cast<uint32_t>(channel.Name.size()));
                    bytes.insert(bytes.end(), channel.Name.begin(), channel.Name.end());
                    bytes.push_back(it->second.InitialState == InitialInputState::None ? 0 : 1);
                    for (const auto& plane : it->second.Current.Planes)
                    {
                        WritePlane(bytes, plane);
                    }
                }
            }
            const VegetationPlane initial;
            for (uint32_t k = 0; k < VegetationKindCount; ++k)
            {
                WritePlane(bytes, chunk ? chunk->Layers[k].Ratio : initial);
            }
            if (lastStep < m_StepIndex)
            {
                // 地図が既に変わっていても、遅れている刻みに使う凍結の強さを保存する。
                WritePlane(bytes, SampleFreeze(coord));
            }
        }
        outBytes = std::move(bytes);
        return true;
    }

    VegetationRestoreResult VegetationState::ReadSave(Container::Span<const uint8_t> bytes, SavedState& out) const noexcept
    {
        using Result = VegetationRestoreResult;
        if (bytes.size() < 8 || !bytes.data() ||
            bytes[0] != 'N' || bytes[1] != 'V' || bytes[2] != 'V' || bytes[3] != 'S')
        {
            return Result::InvalidData;
        }
        SaveReader reader{bytes, 4};
        uint32_t version;
        if (!reader.Read(version) || version != SaveVersion)
        {
            return Result::UnsupportedVersion;
        }

        auto& time = out.Clock;
        uint64_t step;
        uint32_t count;
        if (!reader.Read(time.StepMicroseconds) || !reader.Read(time.StepIndex) || !reader.Read(time.RemainderMicroseconds) ||
            !reader.Read(out.ChunkSizeMeters) || !std::isfinite(out.ChunkSizeMeters) || out.ChunkSizeMeters <= 0.0f ||
            !reader.Read(out.CellsPerSide) || out.CellsPerSide == 0 || out.CellsPerSide > 256 ||
            !reader.Read(out.BakedAssetHash) ||
            !reader.Read(step) || step != time.StepIndex || !reader.Read(count))
        {
            return Result::InvalidData;
        }

        out.Chunks.clear();
        VegetationChunkCoord previous;
        for (uint32_t i = 0; i < count; ++i)
        {
            SavedState::SavedChunk chunk;
            if (!out.ReadChunk(reader, chunk) || (i != 0 && !CoordLess(previous, chunk.Coord)))
            {
                return Result::InvalidData;
            }
            previous = chunk.Coord;
            out.Chunks.emplace(MakeChunkKey(previous), std::move(chunk));
        }

        return reader.Remaining() == 0 ? Result::Restored : Result::InvalidData;
    }

    VegetationRestoreResult VegetationState::ApplySave(SavedState&& saved, bool bStepChanged,
                                                        const WorldSimulationClock& clock) noexcept
    {
        using Result = VegetationRestoreResult;
        const float size = saved.ChunkSizeMeters;
        const uint32_t side = saved.CellsPerSide;
        Result result = Result::Restored;
        if (saved.BakedAssetHash != m_BakedAssetHash)
        {
            NORVES_LOG_WARNING("VegetationState", "焼いた資産のハッシュが異なるため保存した植生の差を破棄します。");
            result = Result::DiscardedAssetMismatch;
        }
        else if (bStepChanged || side != m_CellsPerSide || !SameBits(size, m_Config.ChunkSizeMeters))
        {
            NORVES_LOG_WARNING("VegetationState", "設定が異なるため保存した植生の差を破棄します。"
                               "stepChanged=%d sizeChanged=%d cellsChanged=%d",
                               bStepChanged, !SameBits(size, m_Config.ChunkSizeMeters), side != m_CellsPerSide);
            result = Result::DiscardedConfigMismatch;
        }
        if (result != Result::Restored)
        {
            saved.Chunks.clear();
        }

        m_StepIndex = clock.GetStepIndex();
        SetStepDays(clock.GetStepDays());
        m_Active.clear();
        m_FreezeByChunk.clear();
        for (auto& [key, detached] : m_Detached)
        {
            detached.LastStep = m_StepIndex;
        }
        for (const auto& [key, entry] : saved.Chunks)
        {
            m_Chunks[key].Coord = entry.Coord;
        }

        for (auto it = m_Chunks.begin(); it != m_Chunks.end();)
        {
            auto& [key, chunk] = *it;
            // 復元前の入力は控えだけ残す。保存にない座標はこの値で落ち着かせる。
            for (auto input = chunk.Inputs.begin(); input != chunk.Inputs.end();)
            {
                if (input->second.InitialState != InitialInputState::Received)
                {
                    input = chunk.Inputs.erase(input);
                    continue;
                }
                input->second.Current = input->second.Initial;
                ++input;
            }
            const auto found = saved.Chunks.find(key);
            if (found == saved.Chunks.end())
            {
                RebuildTargets(chunk, true);
                if (chunk.Inputs.empty())
                {
                    it = m_Chunks.erase(it);
                    continue;
                }
                ++it;
                continue;
            }

            auto& entry = found->second;
            for (auto& [name, input] : entry.Inputs)
            {
                InputRecord& record = chunk.Inputs[RegisterInput(name)];
                record.Current = std::move(input.Current);
                if (input.bHasInitial && record.InitialState != InitialInputState::Received)
                {
                    record.InitialState = InitialInputState::Pending;
                }
            }
            // 保存にない口の控えは、始まりから掛かっていた値として割合にも反映する。
            for (const auto& channel : m_Channels)
            {
                const auto input = chunk.Inputs.find(channel.Id);
                if (input != chunk.Inputs.end() && !entry.Inputs.contains(channel.Name))
                {
                    for (uint32_t k = 0; k < VegetationKindCount; ++k)
                    {
                        Multiply(entry.Ratios[k], input->second.Initial.Planes[k]);
                    }
                }
            }
            for (uint32_t k = 0; k < VegetationKindCount; ++k)
            {
                auto& ratio = chunk.Layers[k].Ratio;
                if (!SamePlane(ratio, entry.Ratios[k]))
                {
                    ratio = std::move(entry.Ratios[k]);
                    MarkChanged(chunk.Coord, k);
                }
            }

            RebuildTargets(chunk, false, entry.LastStep < m_StepIndex);
            ++it;
        }

        // 全座標の入力と割合を復元してから、付け外しの状態を変えずに遅れた分を進める。
        for (const auto& [key, entry] : saved.Chunks)
        {
            if (entry.LastStep < m_StepIndex)
            {
                DetachedChunk pending{entry.Coord, entry.LastStep};
                CatchUp(pending, m_StepIndex, &entry.Freeze);
            }
        }
        return result;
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
                CatchUp(detached, m_StepIndex);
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
        const bool bHasInitial = previous && previous->InitialState == InitialInputState::Received;
        if (bHasInitial && SameInput(previous->Initial, input))
        {
            return true;
        }

        // 初めて渡された値は未計算の刻みにも使う。受け取り済みの値を変えるときだけ、
        // 古い入力で追いついてから、今の刻みで差が残っているかを調べる。
        if (bHasInitial)
        {
            CatchUpChunk(coord);
        }

        Chunk& chunk = m_Chunks[MakeChunkKey(coord)];
        chunk.Coord = coord;
        const bool bHasDifference = chunk.HasDifference();
        auto [it, bInserted] = chunk.Inputs.try_emplace(id);
        InputRecord& record = it->second;
        const bool bKeepCurrent = !bInserted && (record.InitialState != InitialInputState::Received || bHasDifference);
        record.Initial = CompactInput(input);
        record.InitialState = InitialInputState::Received;
        if (bKeepCurrent)
        {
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
                    MarkChanged(chunk.Coord, k);
                }
            }
        }
        RebuildTargets(chunk, !bHasDifference);
        return true;
    }

    void VegetationState::RebuildTargets(Chunk& chunk, bool bStartSettled, bool bPending) noexcept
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
            layer.bStopped = false;
            if (bStartSettled && !bEqual)
            {
                layer.Ratio = std::move(target);
                MarkChanged(chunk.Coord, k);
            }
            layer.Target = layer.bSettled ? VegetationPlane{} : std::move(target);
        }

        if (bPending || m_bInSource || !chunk.NeedsStep() || !IsAttached(chunk.Coord))
        {
            m_Active.erase(&chunk);
        }
        else
        {
            m_Active.insert(&chunk);
        }
    }

    void VegetationState::MarkChanged(VegetationChunkCoord coord, uint32_t kind) noexcept
    {
        auto& revisions = m_Revisions[MakeChunkKey(coord)];
        revisions.Coord = coord;
        revisions.Values[kind] = ++m_Revision;
        m_Latest[kind] = m_Revision;
    }

    void VegetationState::SetStepDays(double days) noexcept
    {
        if (days > 0.0 && m_CoefficientDays != days)
        {
            m_CoefficientDays = days;
            for (uint32_t k = 0; k < VegetationKindCount; ++k)
            {
                m_Coefficients[k] = static_cast<float>(-std::expm1(-days / m_Config.TimeConstantDays[k]));
            }
        }
    }

    ProtectionPlane VegetationState::SampleFreeze(VegetationChunkCoord coord) const noexcept
    {
        ProtectionGrid grid;
        const double size = m_Config.ChunkSizeMeters;
        m_Protection.SampleGrid(coord.X * size, coord.Z * size, m_Config.CellSizeMeters,
                                m_CellsPerSide, m_CellsPerSide, grid);
        return std::move(grid.Freeze);
    }

    const ProtectionPlane& VegetationState::GetFreeze(VegetationChunkCoord coord) noexcept
    {
        auto [it, bInserted] = m_FreezeByChunk.try_emplace(MakeChunkKey(coord));
        if (bInserted)
        {
            it->second = SampleFreeze(coord);
        }
        return it->second;
    }

    void VegetationState::Approach(Chunk& chunk, const ProtectionPlane& freeze) noexcept
    {
        for (uint32_t k = 0; k < VegetationKindCount; ++k)
        {
            Layer& layer = chunk.Layers[k];
            if (layer.bSettled || layer.bStopped)
            {
                continue;
            }
            if (freeze.Cells.empty() && freeze.Uniform >= 1.0f)
            {
                layer.bStopped = true;
                continue;
            }

            VegetationPlane& ratio = layer.Ratio;
            if (ratio.Cells.empty() && (!layer.Target.Cells.empty() || !freeze.Cells.empty()))
            {
                ratio.Cells.assign(m_CellsPerSide * m_CellsPerSide, ratio.Uniform);
            }
            const bool bUniform = ratio.Cells.empty();
            const size_t count = bUniform ? 1 : ratio.Cells.size();
            float maxChange = 0.0f;
            bool bChanged = false;
            bool bTargetDiffers = false;
            bool bAtTarget = true;
            for (size_t i = 0; i < count; ++i)
            {
                const float strength = freeze.Get(i);
                if (strength >= 1.0f)
                {
                    continue;
                }
                float& current = bUniform ? ratio.Uniform : ratio.Cells[i];
                const float target = layer.Target.Get(i);
                const float unprotected = ApproachCell(current, target, m_Coefficients[k]);
                // 凍結で遅くなっただけの升目を目標に固定しない。
                maxChange = (std::max)(maxChange, std::abs(unprotected - current));
                const float next = strength == 0.0f ? unprotected
                    : current + (target - current) * m_Coefficients[k] * (1.0f - strength);
                bChanged |= !SameBits(current, next);
                bTargetDiffers |= !SameBits(current, target);
                bAtTarget &= SameBits(next, target);
                current = next;
            }
            if (maxChange < m_Config.SettleThreshold || bAtTarget)
            {
                // 版は固定後の値と刻みの前の値で決める。凍結中の升目に差が残る間は目標を保持する。
                bChanged = bTargetDiffers;
                if (freeze.Cells.empty())
                {
                    ratio = std::move(layer.Target);
                    layer.bSettled = true;
                }
                else
                {
                    for (size_t i = 0; i < count; ++i)
                    {
                        if (freeze.Cells[i] < 1.0f)
                        {
                            ratio.Cells[i] = layer.Target.Get(i);
                        }
                    }
                    Compact(ratio);
                    layer.bSettled = SamePlane(ratio, layer.Target);
                    if (layer.bSettled)
                    {
                        layer.Target = {};
                    }
                    layer.bStopped = !layer.bSettled;
                }
            }
            else
            {
                Compact(ratio);
                layer.bStopped = !bChanged;
            }
            if (bChanged)
            {
                MarkChanged(chunk.Coord, k);
            }
        }
    }

    void VegetationState::OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept
    {
        if (m_bInSource)
        {
            return;
        }
        if (phase == WorldSimulationPhase::TrailDeposit)
        {
            CaptureProtection();
            m_bCapturedAtDeposit = true;
            return;
        }
        if (phase != WorldSimulationPhase::VegetationApproach)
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

        if (!std::isfinite(step.StepDays) || step.StepDays <= 0.0)
        {
            return;
        }
        PrepareStep(m_CoefficientDays > 0.0 && m_CoefficientDays != step.StepDays);
        SetStepDays(step.StepDays);
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            Chunk& chunk = **it;
            Approach(chunk, GetFreeze(chunk.Coord));
            if (!chunk.NeedsStep())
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
        if (it != m_Chunks.end() && it->second.NeedsStep())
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
            CatchUp(it->second, m_StepIndex);
        }
        return true;
    }

    void VegetationState::CatchUpChunkTo(VegetationChunkCoord coord, uint64_t stepIndex) noexcept
    {
        // 入力元がその刻みの踏み跡を求めている間は、植生を再び進めない。
        if (m_bInSource)
        {
            return;
        }
        // 同じ刻みでも、踏み跡の回復が植生より先に終わる。
        stepIndex = (std::min)(stepIndex, m_StepIndex);
        const auto it = m_Detached.find(MakeChunkKey(coord));
        if (it == m_Detached.end() || it->second.LastStep >= stepIndex)
        {
            return;
        }
        // 入力元がなければ、植生がどこまで進んだかは保存時も含めて踏み跡に左右されない。
        for (const Channel& channel : m_Channels)
        {
            if (channel.pSource)
            {
                CatchUp(it->second, stepIndex);
                return;
            }
        }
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
                CatchUp(detached, m_StepIndex);
            }
        }
        return true;
    }

    void VegetationState::CatchUpAllDetached() noexcept
    {
        for (auto& [key, detached] : m_Detached)
        {
            CatchUp(detached, m_StepIndex);
        }
    }

    uint64_t VegetationState::ConstantThrough(const DetachedChunk& detached) const noexcept
    {
        uint64_t through = m_StepIndex;
        for (const Channel& channel : m_Channels)
        {
            if (channel.pSource)
            {
                through = (std::min)(through, channel.pSource->GetConstantThrough(detached.Coord, detached.LastStep));
            }
        }
        return through;
    }

    void VegetationState::CatchUp(DetachedChunk& detached, uint64_t stepIndex,
                                  const ProtectionPlane* pSavedFreeze) noexcept
    {
        if (detached.LastStep >= stepIndex || m_CoefficientDays <= 0.0)
        {
            return;
        }
        const VegetationChunkCoord coord = detached.Coord;
        const uint64_t key = MakeChunkKey(coord);
        auto it = m_Chunks.find(key);
        Chunk* chunk = it == m_Chunks.end() ? nullptr : &it->second;
        m_bInSource = true;
        while (detached.LastStep < stepIndex)
        {
            if (!chunk || !chunk->NeedsStep())
            {
                const uint64_t through = (std::min)(ConstantThrough(detached), stepIndex);
                if (through > detached.LastStep)
                {
                    detached.LastStep = through;
                    if (through == stepIndex)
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
            if (chunk && chunk->NeedsStep())
            {
                Approach(*chunk, pSavedFreeze ? *pSavedFreeze : GetFreeze(coord));
            }
            detached.LastStep = next;
        }
        m_bInSource = false;
        if (chunk && pSavedFreeze)
        {
            // 保存時の凍結で止まった場合も、次の刻みには今の地図で動けるかを調べ直す。
            ResumeChunk(*chunk);
        }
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
        const auto it = m_Revisions.find(MakeChunkKey(coord));
        return it == m_Revisions.end() || kind >= VegetationKind::Count
            ? 0 : it->second.Values[static_cast<uint32_t>(kind)];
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
        for (const auto& [key, chunk] : m_Revisions)
        {
            if (chunk.Values[k] > cursor.Revision)
            {
                outChunks.push_back(chunk.Coord);
            }
        }
        std::sort(outChunks.begin(), outChunks.end(), CoordLess<VegetationChunkCoord>);
        cursor.Revision = m_Latest[k];
        return false;
    }
} // namespace NorvesLib::Core::Vegetation

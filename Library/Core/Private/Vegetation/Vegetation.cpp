#include "Vegetation/Vegetation.h"
#include "SimulationSave.h"
#include "TrailFieldSave.h"
#include "VegetationStateSave.h"

#include "Component/TrailDepositComponent.h"
#include "Rendering/GrassFieldRenderData.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Vegetation/GrassField.h"

#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    Vegetation::Vegetation() noexcept
    {
        // シーンの読み込みで名前から生成できるよう、静的ライブラリ内の型を参照する。
        (void)Component::TrailDepositComponent::StaticClass();
        m_State.m_pProtectionMap = &m_ProtectionMap;
        m_TrailField.m_pProtectionMap = &m_ProtectionMap;
        m_TrailField.m_pVegetationState = &m_State;
        m_TrailField.m_pClockAdvancing = &m_Clock.m_bAdvancing;
        m_Clock.m_pReadingInput = &m_State.m_bInSource;
        m_Clock.RegisterStage(WorldSimulationPhase::TrailDeposit, &m_TrailField);
        m_Clock.RegisterStage(WorldSimulationPhase::TrailDeposit, &m_State);
        m_Clock.RegisterStage(WorldSimulationPhase::TrailDeposit, &m_TrailDepositQueue);
        m_Clock.RegisterStage(WorldSimulationPhase::TrailRecovery, &m_TrailField);
        m_Clock.RegisterStage(WorldSimulationPhase::VegetationApproach, &m_State);
    }

    Vegetation::~Vegetation()
    {
        m_Clock.UnregisterStage(WorldSimulationPhase::TrailDeposit, &m_TrailField);
        m_Clock.UnregisterStage(WorldSimulationPhase::TrailDeposit, &m_State);
        m_Clock.UnregisterStage(WorldSimulationPhase::TrailDeposit, &m_TrailDepositQueue);
        m_Clock.UnregisterStage(WorldSimulationPhase::TrailRecovery, &m_TrailField);
        m_Clock.UnregisterStage(WorldSimulationPhase::VegetationApproach, &m_State);
    }

    WorldSimulationClock& Vegetation::GetWorldSimulationClock() noexcept
    {
        return m_Clock;
    }

    const WorldSimulationClock& Vegetation::GetWorldSimulationClock() const noexcept
    {
        return m_Clock;
    }

    VegetationState& Vegetation::GetVegetationState() noexcept
    {
        return m_State;
    }

    const VegetationState& Vegetation::GetVegetationState() const noexcept
    {
        return m_State;
    }

    TrailField& Vegetation::GetTrailField() noexcept
    {
        return m_TrailField;
    }

    const TrailField& Vegetation::GetTrailField() const noexcept
    {
        return m_TrailField;
    }

    TrailDepositQueue& Vegetation::GetTrailDepositQueue() noexcept
    {
        return m_TrailDepositQueue;
    }

    const TrailDepositQueue& Vegetation::GetTrailDepositQueue() const noexcept
    {
        return m_TrailDepositQueue;
    }

    bool Vegetation::ResetSimulation() noexcept
    {
        if (!m_Clock.Reset() || !m_State.Reset(0) || !m_TrailField.Reset(0))
        {
            return false;
        }
        m_TrailDepositQueue.Clear();
        if (m_TrailDepositGatherer)
        {
            m_TrailDepositGatherer->DiscardHistory();
        }
        return true;
    }

    namespace
    {
        constexpr uint32_t WorldSaveVersion = 2;

        bool ReadSection(Simulation::SaveReader& reader, Container::Span<const uint8_t>& section) noexcept
        {
            uint64_t length;
            if (!reader.Read(length) || length > reader.Remaining())
            {
                return false;
            }
            section = reader.Data.subspan(reader.Offset, static_cast<size_t>(length));
            reader.Offset += section.size();
            return true;
        }
    }

    bool Vegetation::SerializeSimulation(Simulation::Bytes& outBytes) const noexcept
    {
        if (m_Clock.IsBusy())
        {
            return false;
        }

        const auto clock = m_Clock.CaptureState();
        Simulation::Bytes vegetation;
        Simulation::Bytes trails;
        Simulation::Bytes deposits;
        if (!m_State.Serialize(clock, vegetation) || !m_TrailField.Serialize(clock, trails) ||
            !m_TrailDepositQueue.Serialize(deposits))
        {
            return false;
        }

        Simulation::Bytes bytes{'N', 'V', 'W', 'S'};
        Simulation::Write(bytes, WorldSaveVersion);
        Simulation::Write(bytes, static_cast<uint64_t>(vegetation.size()));
        bytes.insert(bytes.end(), vegetation.begin(), vegetation.end());
        Simulation::Write(bytes, static_cast<uint64_t>(trails.size()));
        bytes.insert(bytes.end(), trails.begin(), trails.end());
        Simulation::Write(bytes, static_cast<uint64_t>(deposits.size()));
        bytes.insert(bytes.end(), deposits.begin(), deposits.end());
        outBytes = std::move(bytes);
        return true;
    }

    VegetationRestoreResult Vegetation::RestoreSimulation(Container::Span<const uint8_t> bytes) noexcept
    {
        using Result = VegetationRestoreResult;
        if (m_Clock.IsBusy())
        {
            return Result::Busy;
        }
        if (!bytes.data() || bytes.size() < 4 || bytes[0] != 'N' || bytes[1] != 'V' || bytes[3] != 'S')
        {
            return Result::InvalidData;
        }
        if (bytes[2] == 'V')
        {
            return Result::UnsupportedVersion;
        }
        Simulation::SaveReader reader{bytes, 4};
        uint32_t version;
        if (bytes[2] != 'W' || !reader.Read(version))
        {
            return Result::InvalidData;
        }
        if (version != 1 && version != WorldSaveVersion)
        {
            return Result::UnsupportedVersion;
        }

        Container::Span<const uint8_t> vegetation;
        Container::Span<const uint8_t> trails;
        Container::Span<const uint8_t> deposits;
        if (!ReadSection(reader, vegetation) || !ReadSection(reader, trails) ||
            (version >= 2 && !ReadSection(reader, deposits)) || reader.Remaining() != 0)
        {
            return Result::InvalidData;
        }

        VegetationState::SavedState saved;
        TrailField::SavedState savedTrails;
        auto result = m_State.ReadSave(vegetation, saved);
        if (result != Result::Restored)
        {
            return result;
        }
        result = m_TrailField.ReadSave(trails, saved.Clock, savedTrails);
        if (result != Result::Restored)
        {
            return result;
        }

        TrailDepositQueue::SavedState savedDeposits;
        if (version >= 2)
        {
            result = TrailDepositQueue::ReadSave(deposits, saved.Clock, savedTrails, savedDeposits);
            if (result != Result::Restored)
            {
                return result;
            }
        }

        // すべての節の検査が済んでから時刻を戻す。
        bool bStepChanged;
        if (!m_Clock.RestoreState(saved.Clock, &bStepChanged))
        {
            return Result::InvalidData;
        }

        // 植生が追いつく途中で CatchUpChunkTo を呼ぶと、その刻みの踏み跡を読めるようにする。
        // 先に踏み跡の起点だけを戻し、植生が追いついてから残りの刻みを進める。
        const auto trailResult = m_TrailField.ApplySave(savedTrails, bStepChanged, m_Clock);
        result = m_State.ApplySave(std::move(saved), bStepChanged, m_Clock);
        m_TrailField.FinishRestore(savedTrails);
        m_TrailDepositQueue.ApplySave(std::move(savedDeposits), trailResult);
        if (m_TrailDepositGatherer)
        {
            m_TrailDepositGatherer->DiscardHistory();
        }
        return result == Result::Restored ? trailResult : result;
    }

    bool Vegetation::RegisterGrassField(GrassField* pField)
    {
        if (pField == nullptr || (m_pGrassField != nullptr && m_pGrassField != pField))
        {
            return false;
        }
        if (m_pGrassField != pField)
        {
            m_pGrassField = pField;
            m_bPublishedOnce = false;
        }
        return true;
    }

    bool Vegetation::UnregisterGrassField(GrassField* pField)
    {
        if (pField == nullptr || m_pGrassField != pField)
        {
            return false;
        }
        m_pGrassField = nullptr;
        m_GroundHeightField.reset();
        m_PublishedData.reset();
        m_Undergrowth = {};
        m_bPublishedOnce = false;
        return true;
    }

    GrassField* Vegetation::GetGrassField()
    {
        return m_pGrassField;
    }

    const GrassField* Vegetation::GetGrassField() const
    {
        return m_pGrassField;
    }

    void Vegetation::SetGroundHeightField(Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField> heightField)
    {
        m_GroundHeightField = std::move(heightField);
    }

    const Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField>& Vegetation::GetGroundHeightField() const
    {
        return m_GroundHeightField;
    }

    DrynessMap& Vegetation::GetDrynessMap()
    {
        return m_DrynessMap;
    }

    const DrynessMap& Vegetation::GetDrynessMap() const
    {
        return m_DrynessMap;
    }

    ProtectionMap& Vegetation::GetProtectionMap()
    {
        return m_ProtectionMap;
    }

    const ProtectionMap& Vegetation::GetProtectionMap() const
    {
        return m_ProtectionMap;
    }

    void Vegetation::Tick(float worldDeltaSeconds)
    {
        // 段の実行中には系を登録できないため、最初の部品が付いた後、固定歩の前に登録する。
        if (m_TrailDepositGatherer)
        {
            m_TrailDepositGatherer->EnsureFixedEnd();
        }
        m_DrynessMap.Tick(worldDeltaSeconds);
    }

    void Vegetation::PublishDrynessSources(Rendering::RenderWorld& renderWorld, float focusX, float focusZ)
    {
        m_DrynessMap.CollectGpuSources(focusX, focusZ, m_GpuDrynessSources);
        m_RenderDrynessSources.clear();
        for (size_t i = 0; i < m_GpuDrynessSources.size() && i < Rendering::WorldFieldDrynessMaxSources; ++i)
        {
            const auto& source = m_GpuDrynessSources[i];
            Rendering::WorldFieldDrynessSource renderSource{};
            renderSource.CenterXZ[0] = source.CenterX;
            renderSource.CenterXZ[1] = source.CenterZ;
            renderSource.RadiusA = source.RadiusA;
            renderSource.RadiusB = source.RadiusB;
            renderSource.CosYaw = std::cos(source.Yaw);
            renderSource.SinYaw = std::sin(source.Yaw);
            renderSource.Falloff = source.Falloff;
            renderSource.Level = source.CurrentLevel;
            m_RenderDrynessSources.push_back(renderSource);
        }
        renderWorld.SetWorldFieldDryness({m_RenderDrynessSources.data(), m_RenderDrynessSources.size()});
    }

    void Vegetation::PublishRenderData(Rendering::RenderWorld& renderWorld)
    {
        if (m_bPublishedOnce && (!m_pGrassField ||
            (m_PublishedData && m_PublishedData->FieldId == m_pGrassField->GetFieldId() &&
             m_PublishedData->ContentRevision == m_pGrassField->GetRevision() &&
             m_PublishedData->GroundHeightField == m_GroundHeightField)))
        {
            return;
        }

        auto data = m_pGrassField ? m_pGrassField->BuildRenderDataWithGround(m_GroundHeightField) : nullptr;
        bool bPublishUndergrowth = true;
        if (!data || data->Chunks.empty())
        {
            m_Undergrowth = {};
        }
        else
        {
            Container::VariableArray<GrassChunkCoord> changedChunks;
            const bool bCanUpdate = m_bPublishedOnce && m_PublishedData && m_Undergrowth.bValid &&
                m_PublishedData->FieldId == data->FieldId && m_PublishedData->SpeciesRevision == data->SpeciesRevision &&
                m_pGrassField->CollectChangedChunks(m_PublishedData->ContentRevision, changedChunks);
            if (!bCanUpdate)
            {
                m_Undergrowth.bValid = m_pGrassField->BuildSkyOcclusionUndergrowth(
                    m_Undergrowth.Layout, m_Undergrowth.Texels);
            }
            else if (!changedChunks.empty())
            {
                m_Undergrowth.bValid = m_pGrassField->UpdateSkyOcclusionUndergrowth(
                    changedChunks, m_Undergrowth.Layout, m_Undergrowth.Texels);
            }
            else
            {
                bPublishUndergrowth = false;
            }
        }

        renderWorld.SetGrassField(data);
        m_PublishedData = std::move(data);
        if (!m_Undergrowth.bValid)
        {
            renderWorld.RemoveExtensionData(Rendering::kSkyOcclusionUndergrowthLayoutKey.Name);
            renderWorld.RemoveExtensionData(Rendering::kSkyOcclusionUndergrowthKey.Name);
        }
        else if (bPublishUndergrowth)
        {
            renderWorld.SetExtensionData(Rendering::kSkyOcclusionUndergrowthLayoutKey, m_Undergrowth.Layout);
            renderWorld.SetExtensionArray(Rendering::kSkyOcclusionUndergrowthKey,
                Container::Span<const Rendering::SkyOcclusionUndergrowthTexel>{m_Undergrowth.Texels});
        }
        m_bPublishedOnce = true;
    }
} // namespace NorvesLib::Core::Vegetation

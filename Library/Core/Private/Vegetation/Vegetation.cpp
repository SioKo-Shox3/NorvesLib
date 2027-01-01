#include "Vegetation/Vegetation.h"
#include "VegetationStateSave.h"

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
        m_State.SetProtectionMap(&m_ProtectionMap);
        m_TrailField.SetProtectionMap(&m_ProtectionMap);
        m_Clock.m_pReadingInput = &m_State.m_bInSource;
        m_Clock.RegisterStage(WorldSimulationPhase::TrailRecovery, &m_TrailField);
        m_Clock.RegisterStage(WorldSimulationPhase::VegetationApproach, &m_State);
    }

    Vegetation::~Vegetation()
    {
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

    bool Vegetation::ResetSimulation() noexcept
    {
        return m_Clock.Reset() && m_State.Reset(0) && m_TrailField.Reset(0);
    }

    bool Vegetation::SerializeSimulation(Container::VariableArray<uint8_t>& outBytes) const noexcept
    {
        return !m_Clock.IsBusy() && m_State.Serialize(m_Clock.CaptureState(), outBytes);
    }

    VegetationRestoreResult Vegetation::RestoreSimulation(Container::Span<const uint8_t> bytes) noexcept
    {
        if (m_Clock.IsBusy())
        {
            return VegetationRestoreResult::Busy;
        }

        VegetationState::SavedState saved;
        const auto result = m_State.ReadSave(bytes, saved);
        if (result != VegetationRestoreResult::Restored)
        {
            return result;
        }

        // 時計が端数と通算を検査し、復元に成功したときだけ植生にも反映する。
        bool bStepChanged;
        if (!m_Clock.RestoreState(saved.Clock, &bStepChanged))
        {
            return VegetationRestoreResult::InvalidData;
        }
        return m_State.ApplySave(std::move(saved), bStepChanged, m_Clock);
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

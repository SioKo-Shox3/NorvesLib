#include "Vegetation/Vegetation.h"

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
        m_Clock.m_pReadingInput = &m_State.m_bInSource;
        m_Clock.RegisterStage(WorldSimulationPhase::VegetationApproach, &m_State);
    }

    Vegetation::~Vegetation()
    {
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

    bool Vegetation::ResetSimulation() noexcept
    {
        return m_Clock.Reset() && m_State.Reset(0);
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

        Container::VariableArray<VegetationState::DetachedChunk> pending;
        const auto result = m_State.Restore(bytes, m_Clock, pending);
        // 追いつきでは入力を問い合わせるため、入力の持ち主もすべて復元してから進める。
        for (auto& chunk : pending)
        {
            m_State.CatchUp(chunk);
        }
        return result;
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
        const uint64_t revision = m_pGrassField != nullptr ? m_pGrassField->GetRevision() : 0;
        if (m_bPublishedOnce && m_pPublishedField == m_pGrassField && m_PublishedRevision == revision &&
            m_pPublishedGroundHeightField == m_GroundHeightField.get())
        {
            return;
        }

        if (m_pGrassField != nullptr)
        {
            auto built = m_pGrassField->BuildRenderData();
            if (m_GroundHeightField)
            {
                auto withGround = Container::MakeShared<Rendering::GrassFieldRenderData>(*built);
                withGround->GroundHeightField = m_GroundHeightField;
                built = std::move(withGround);
            }
            renderWorld.SetGrassField(std::move(built));
        }
        else
        {
            renderWorld.SetGrassField(nullptr);
        }
        Rendering::SkyOcclusionFieldLayout layout{};
        Container::VariableArray<Rendering::SkyOcclusionUndergrowthTexel> texels;
        if (m_pGrassField != nullptr && m_pGrassField->BuildSkyOcclusionUndergrowth(layout, texels))
        {
            renderWorld.SetExtensionData(Rendering::kSkyOcclusionUndergrowthLayoutKey, layout);
            renderWorld.SetExtensionArray(Rendering::kSkyOcclusionUndergrowthKey,
                Container::Span<const Rendering::SkyOcclusionUndergrowthTexel>{texels.data(), texels.size()});
        }
        else
        {
            renderWorld.RemoveExtensionData(Rendering::kSkyOcclusionUndergrowthLayoutKey.Name);
            renderWorld.RemoveExtensionData(Rendering::kSkyOcclusionUndergrowthKey.Name);
        }
        m_PublishedRevision = revision;
        m_pPublishedField = m_pGrassField;
        m_pPublishedGroundHeightField = m_GroundHeightField.get();
        m_bPublishedOnce = true;
    }
} // namespace NorvesLib::Core::Vegetation

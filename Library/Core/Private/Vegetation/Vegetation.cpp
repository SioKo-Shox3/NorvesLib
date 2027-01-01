#include "Vegetation/Vegetation.h"

#include "Rendering/GrassFieldRenderData.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Vegetation/GrassField.h"

#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        struct ChunkChanges
        {
            Container::VariableArray<GrassChunkCoord> Coords;
            bool bAllChanged = true;
        };

        ChunkChanges CollectChunkChanges(const Rendering::GrassFieldRenderData& previous,
                                        const Rendering::GrassFieldRenderData& current)
        {
            const auto less = [](const auto& left, const auto& right)
            {
                return left.ChunkZ < right.ChunkZ || (left.ChunkZ == right.ChunkZ && left.ChunkX < right.ChunkX);
            };

            ChunkChanges changes;
            auto oldChunk = previous.Chunks.begin();
            auto newChunk = current.Chunks.begin();
            while (oldChunk != previous.Chunks.end() || newChunk != current.Chunks.end())
            {
                if (newChunk == current.Chunks.end() ||
                    (oldChunk != previous.Chunks.end() && less(*oldChunk, *newChunk)))
                {
                    changes.Coords.push_back({oldChunk->ChunkX, oldChunk->ChunkZ});
                    ++oldChunk;
                }
                else if (oldChunk == previous.Chunks.end() || less(*newChunk, *oldChunk))
                {
                    changes.Coords.push_back({newChunk->ChunkX, newChunk->ChunkZ});
                    ++newChunk;
                }
                else
                {
                    if (oldChunk->ContentRevision != newChunk->ContentRevision)
                    {
                        changes.Coords.push_back({newChunk->ChunkX, newChunk->ChunkZ});
                    }
                    else
                    {
                        changes.bAllChanged = false;
                    }
                    ++oldChunk;
                    ++newChunk;
                }
            }
            return changes;
        }
    } // namespace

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
            ChunkChanges changes;
            if (m_bPublishedOnce && m_PublishedData && m_Undergrowth.bValid &&
                m_PublishedData->FieldId == data->FieldId && m_PublishedData->SpeciesRevision == data->SpeciesRevision)
            {
                changes = CollectChunkChanges(*m_PublishedData, *data);
            }

            // チャンクが散在すると、全件が変わっても更新範囲の合計は全域に届かない。
            if (changes.bAllChanged)
            {
                m_Undergrowth.bValid = m_pGrassField->BuildSkyOcclusionUndergrowth(
                    m_Undergrowth.Layout, m_Undergrowth.Texels);
            }
            else if (!changes.Coords.empty())
            {
                m_Undergrowth.bValid = m_pGrassField->UpdateSkyOcclusionUndergrowth(
                    changes.Coords, m_Undergrowth.Layout, m_Undergrowth.Texels);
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

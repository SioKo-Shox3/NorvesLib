// クック済み草原の読み込みと、再生中の登録・公開・解除を行う。
// 地形の高さ場に追従し、植生の草の割合を密度と丈に反映する。
#include "Component/GrassFieldComponent.h"

#include "Asset/AssetFileReader.h"
#include "Asset/AssetSystem.h"
#include "Asset/CookedGrassFieldFormat.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include "Object/World.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/PathTracingCamera.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Vegetation/GrassField.h"
#include "Vegetation/GrassFieldAsset.h"
#include "Vegetation/GrassSpecies.h"
#include "Vegetation/GrassVegetationApplier.h"
#include "Vegetation/TerrainGroundHeightSource.h"
#include "Vegetation/Vegetation.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Core::Component
{
    namespace
    {
        bool LoadSpeciesTable(const Asset::AssetSystem& assetSystem, const Container::String& path,
                              Vegetation::GrassSpeciesTable& outTable)
        {
            const auto resolved = assetSystem.ResolveAsset(path, Asset::AssetKind::Raw);
            Asset::AssetBlob blob = resolved.Blob;
            if (!resolved.Succeeded())
            {
                // Raw の解決が失敗した場合も、同じ loose ルートから直接読む。
                const auto& root = assetSystem.GetLooseAssetRoot();
                const Asset::AssetFileReader reader = root.empty() ? Asset::AssetFileReader() : Asset::AssetFileReader(root);
                Asset::AssetReadRequest request;
                request.InputPath = path;
                request.bAllowAbsolutePath = false;
                const auto loose = reader.Read(request);
                if (!loose.Succeeded())
                {
                    LOG_WARNING("GRASS_FIELD_SPECIES_TABLE path=%s status=ReadFailed code=%u 種別表を読めないため既定値を使います",
                                path.c_str(), static_cast<uint32_t>(loose.Status));
                    return false;
                }
                blob = loose.Blob;
            }

            const auto bytes = blob.GetSpan();
            size_t offset = 0;
            if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
            {
                offset = 3;
            }
            Container::String json;
            if (bytes.size() > offset)
            {
                json.append(reinterpret_cast<const char*>(bytes.data() + offset), bytes.size() - offset);
            }
            Container::String error;
            if (!Vegetation::TryParseGrassSpeciesTable(json, outTable, &error))
            {
                LOG_WARNING("GRASS_FIELD_SPECIES_TABLE path=%s status=ParseFailed 種別表を読めないため既定値を使います: %s",
                            path.c_str(), error.c_str());
                return false;
            }
            return true;
        }
    } // namespace

    IMPLEMENT_CLASS(GrassFieldComponent, Component)

    GrassFieldComponent::GrassFieldComponent()
        : Component()
    {
        SetDefaults();
    }

    GrassFieldComponent::GrassFieldComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    GrassFieldComponent::GrassFieldComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    GrassFieldComponent::~GrassFieldComponent() = default;

    void GrassFieldComponent::SetDefaults()
    {
        SetCookedFieldPath({});
        SetSpeciesTablePath("Assets/Vegetation/GrassSpecies.json");
        SetUseTerrainGround(true);
        const Vegetation::GrassVegetationApplySettings defaults;
        SetMaxVegetationChunksPerFrame(defaults.MaxChunksPerFrame);
        SetHiddenVegetationChunksFirst(defaults.bHiddenChunksFirst);
        SetTickEnabled(false);
    }

    void GrassFieldComponent::BeginPlay()
    {
        if (bBegunPlay)
        {
            return;
        }
        Component::BeginPlay();

        const Container::String fieldPath = GetCookedFieldPath();
        Engine::Engine* engine = Engine::GEngine;
        Entity* owner = GetOwner();
        World* world = owner ? owner->GetWorld() : nullptr;
        if (!engine || !world)
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=MissingEngineOrWorld エンジンまたは所有者の World がありません",
                        fieldPath.c_str());
            return;
        }
        if (fieldPath.empty())
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=EmptyPath 草原のパスがありません", fieldPath.c_str());
            return;
        }
        const auto assetSystem = engine->GetTerrainSystem().GetAssetSystem();
        if (!assetSystem)
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=MissingAssetSystem 資産システムがありません",
                        fieldPath.c_str());
            return;
        }
        const auto resolved = assetSystem->ResolveAsset(fieldPath, Asset::AssetKind::World);
        if (!resolved.UsedCooked())
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=NotCooked code=%u reason=%s クック済み草原を読めません",
                        fieldPath.c_str(), static_cast<uint32_t>(resolved.Status), resolved.Reason.c_str());
            return;
        }
        const auto parsed = Asset::ParseCookedGrassField(resolved.Blob);
        if (!parsed.Succeeded())
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=%s 草原を解析できません",
                        fieldPath.c_str(), Asset::GetCookedGrassFieldParseStatusName(parsed.Status));
            return;
        }

        Vegetation::GrassSpeciesTable loadedTable;
        const Container::String speciesPath = GetSpeciesTablePath();
        (void)LoadSpeciesTable(*assetSystem, speciesPath, loadedTable);
        Container::String missingNames;
        m_Field = Vegetation::BuildGrassFieldFromCooked(parsed.Field, loadedTable, missingNames);
        if (!m_Field)
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=BuildFailed 草原を構築できません", fieldPath.c_str());
            return;
        }
        if (!missingNames.empty())
        {
            LOG_WARNING("GRASS_FIELD_SPECIES_TABLE path=%s status=MissingSpecies names=%s 表にない種別を既定値で補います",
                        speciesPath.c_str(), missingNames.c_str());
        }
        const bool bUseTerrainGround = GetUseTerrainGround();
        if (bUseTerrainGround)
        {
            m_GroundSource = Container::MakeUnique<Vegetation::TerrainGroundHeightSource>(&engine->GetTerrainSystem());
            m_Field->SetGroundHeightSource(m_GroundSource.get());
        }
        auto& vegetation = engine->GetVegetation();
        if (!vegetation.RegisterGrassField(m_Field.get()))
        {
            LOG_WARNING("GRASS_FIELD_COMPONENT_SKIPPED path=%s status=AlreadyRegistered 別の草原が登録されています",
                        fieldPath.c_str());
            m_Field.reset();
            m_GroundSource.reset();
            return;
        }
        m_RegisteredEngine = engine;
        m_RegisteredFieldPath = fieldPath;

        const auto& chunks = parsed.Field.Chunks;
        Container::VariableArray<Vegetation::GrassChunkUpdate> updates;
        updates.reserve(chunks.size());
        m_GroundQueryX = 0.0f;
        m_GroundQueryZ = 0.0f;
        if (!chunks.empty())
        {
            int32_t minX = chunks.front().X;
            int32_t maxX = minX;
            int32_t minZ = chunks.front().Z;
            int32_t maxZ = minZ;
            for (uint32_t index = 0; index < chunks.size(); ++index)
            {
                const auto& chunk = chunks[index];
                updates.push_back({{chunk.X, chunk.Z}, parsed.Field.GetLayerA(index), parsed.Field.GetLayerB(index)});
                minX = std::min(minX, chunk.X);
                maxX = std::max(maxX, chunk.X);
                minZ = std::min(minZ, chunk.Z);
                maxZ = std::max(maxZ, chunk.Z);
            }
            const double halfChunkSize = 0.5 * parsed.Field.ChunkSizeMeters;
            m_GroundQueryX = static_cast<float>((static_cast<double>(minX) + maxX + 1.0) * halfChunkSize);
            m_GroundQueryZ = static_cast<float>((static_cast<double>(minZ) + maxZ + 1.0) * halfChunkSize);
        }

        m_VegetationApplier = Container::MakeUnique<Vegetation::GrassVegetationApplier>(
            *m_Field, vegetation.GetVegetationState());
        if (!m_VegetationApplier->SetBakedChunks(updates))
        {
            LOG_WARNING("GRASS_FIELD_VEGETATION path=%s status=SetBakedChunksFailed 草の割合を反映できないため焼いた草原を使います",
                        fieldPath.c_str());
            m_VegetationApplier.reset();
        }

        if (bUseTerrainGround)
        {
            m_GroundHeightField = engine->GetTerrainSystem().FindTerrain(m_GroundQueryX, m_GroundQueryZ);
            vegetation.SetGroundHeightField(m_GroundHeightField);
        }
        if (!world->FindComponentTick(StaticClass()))
        {
            ComponentTickRegistration tick;
            tick.Name = "GrassField.Update";
            tick.Run = [](Component& component, float)
            {
                static_cast<GrassFieldComponent&>(component).UpdateGrassField();
            };
            tick.TimeChannel = Engine::TimeChannel::Unscaled;
            world->RegisterComponentTick(StaticClass(), tick);
        }
        SetTickEnabled(true);
        vegetation.PublishRenderData(engine->GetRenderWorld());
        LOG_INFO("GRASS_FIELD_COMPONENT_REGISTERED path=%s chunks=%u species=%u ground=%s 草原を登録しました",
                 fieldPath.c_str(), m_Field->GetChunkCount(), m_Field->GetSpeciesTable().GetCount(),
                 bUseTerrainGround ? "terrain" : "flat");
    }

    bool GrassFieldComponent::IsFieldRegistered() const
    {
        return m_RegisteredEngine && m_Field && m_RegisteredEngine->GetVegetation().GetGrassField() == m_Field.get();
    }

    bool GrassFieldComponent::SetBakedChunks(Container::Span<const Vegetation::GrassChunkUpdate> updates)
    {
        if (!IsFieldRegistered() || !m_VegetationApplier || !m_VegetationApplier->SetBakedChunks(updates))
        {
            return false;
        }
        m_RegisteredEngine->GetVegetation().PublishRenderData(m_RegisteredEngine->GetRenderWorld());
        return true;
    }

    void GrassFieldComponent::UpdateGrassField()
    {
        if (!IsFieldRegistered())
        {
            return;
        }

        const bool bGroundChanged = GetUseTerrainGround() && FollowTerrainHeightField();
        bool bGrassChanged = false;
        if (m_VegetationApplier && m_VegetationApplier->CollectPending())
        {
            Vegetation::GrassVegetationApplySettings settings;
            settings.MaxChunksPerFrame = GetMaxVegetationChunksPerFrame();
            settings.bHiddenChunksFirst = GetHiddenVegetationChunksFirst();

            Vegetation::GrassVegetationView view;
            const auto* pView = (settings.bHiddenChunksFirst && BuildVegetationView(view)) ? &view : nullptr;
            bGrassChanged = m_VegetationApplier->ApplyPending(settings, pView);
        }
        if (bGroundChanged || bGrassChanged)
        {
            m_RegisteredEngine->GetVegetation().PublishRenderData(m_RegisteredEngine->GetRenderWorld());
        }
    }

    bool GrassFieldComponent::FollowTerrainHeightField()
    {
        auto heightField = m_RegisteredEngine->GetTerrainSystem().FindTerrain(m_GroundQueryX, m_GroundQueryZ);
        if (heightField.get() == m_GroundHeightField.get())
        {
            return false;
        }

        m_GroundHeightField = std::move(heightField);
        m_RegisteredEngine->GetVegetation().SetGroundHeightField(m_GroundHeightField);
        LOG_INFO("GRASS_FIELD_GROUND path=%s ground=%s 草原の描画データに使う地面を更新しました",
                 m_RegisteredFieldPath.c_str(), m_GroundHeightField ? "terrain" : "flat");
        return true;
    }

    bool GrassFieldComponent::BuildVegetationView(Vegetation::GrassVegetationView& outView)
    {
        Math::AABB ground; // 高さ場がなければ最小・最大ともに 0。
        if (GetUseTerrainGround() && m_GroundHeightField && !m_GroundHeightField->GetBounds(ground))
        {
            return false;
        }

        float maxHeight = 0.0f;
        for (const auto& species : m_Field->GetSpeciesTable().GetAll())
        {
            maxHeight = std::max(maxHeight, species.HeightMaxMeters);
        }
        outView.MinY = ground.Min.y;
        outView.MaxY = ground.Max.y + maxHeight;

        auto camera = m_RegisteredEngine->GetRenderWorld().GetRenderingCoordinator().GetMainCamera();
        const float aspect = camera.Viewport.Width > 0.0f && camera.Viewport.Height > 0.0f
                                 ? camera.Viewport.Width / camera.Viewport.Height
                                 : camera.AspectRatio;
        Rendering::ResolveCameraLens(camera, aspect);
        const auto viewProjection = Rendering::CameraViewConstants::BuildCullingViewProjectionMatrix(camera, aspect);
        outView.Frustum = Math::MatrixUtils::ExtractClipSpaceFrustumPlanes(
            viewProjection, Math::ClipSpaceDepthRange::ZeroToOne);
        outView.CameraPosition = Math::Vector3(camera.PositionX, camera.PositionY, camera.PositionZ);
        return true;
    }

    void GrassFieldComponent::EndPlay()
    {
        SetTickEnabled(false);
        if (m_RegisteredEngine && m_Field)
        {
            auto& vegetation = m_RegisteredEngine->GetVegetation();
            const bool bUnregistered = vegetation.UnregisterGrassField(m_Field.get());
            vegetation.PublishRenderData(m_RegisteredEngine->GetRenderWorld());
            // 先にほかから解除されていたときは、ここで解除したことにしない。
            if (bUnregistered)
            {
                LOG_INFO("GRASS_FIELD_COMPONENT_UNREGISTERED path=%s chunks=%u 草原の登録を解除しました",
                         m_RegisteredFieldPath.c_str(), m_Field->GetChunkCount());
            }
        }
        m_RegisteredEngine = nullptr;
        m_RegisteredFieldPath.clear();
        m_VegetationApplier.reset();
        m_Field.reset();
        m_GroundSource.reset();
        m_GroundHeightField.reset();
        Component::EndPlay();
    }
} // namespace NorvesLib::Core::Component

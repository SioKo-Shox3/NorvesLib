// クック済み草原の読み込みと、再生中の登録・公開・解除を行う。
// 地形の高さ場を見張り、切り替わるたびに草の場の描画データへ載せる。
#include "Component/GrassFieldComponent.h"

#include "Asset/AssetFileReader.h"
#include "Asset/AssetSystem.h"
#include "Asset/CookedGrassFieldFormat.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Vegetation/GrassField.h"
#include "Vegetation/GrassFieldAsset.h"
#include "Vegetation/GrassSpecies.h"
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
        m_GroundQueryX = 0.0f;
        m_GroundQueryZ = 0.0f;
        if (!chunks.empty())
        {
            int32_t minX = chunks.front().X;
            int32_t maxX = minX;
            int32_t minZ = chunks.front().Z;
            int32_t maxZ = minZ;
            for (const auto& chunk : chunks)
            {
                minX = std::min(minX, chunk.X);
                maxX = std::max(maxX, chunk.X);
                minZ = std::min(minZ, chunk.Z);
                maxZ = std::max(maxZ, chunk.Z);
            }
            const double halfChunkSize = 0.5 * parsed.Field.ChunkSizeMeters;
            m_GroundQueryX = static_cast<float>((static_cast<double>(minX) + maxX + 1.0) * halfChunkSize);
            m_GroundQueryZ = static_cast<float>((static_cast<double>(minZ) + maxZ + 1.0) * halfChunkSize);
        }

        if (bUseTerrainGround)
        {
            m_GroundHeightField = engine->GetTerrainSystem().FindTerrain(m_GroundQueryX, m_GroundQueryZ);
            vegetation.SetGroundHeightField(m_GroundHeightField);
            if (!world->FindComponentTick(StaticClass()))
            {
                ComponentTickRegistration tick;
                tick.Name = "GrassField.FollowTerrain";
                tick.Run = [](Component& component, float)
                {
                    static_cast<GrassFieldComponent&>(component).FollowTerrainHeightField();
                };
                tick.TimeChannel = Engine::TimeChannel::Unscaled;
                world->RegisterComponentTick(StaticClass(), tick);
            }
            SetTickEnabled(true);
        }
        vegetation.PublishRenderData(engine->GetRenderWorld());
        LOG_INFO("GRASS_FIELD_COMPONENT_REGISTERED path=%s chunks=%u species=%u ground=%s 草原を登録しました",
                 fieldPath.c_str(), m_Field->GetChunkCount(), m_Field->GetSpeciesTable().GetCount(),
                 bUseTerrainGround ? "terrain" : "flat");
    }

    void GrassFieldComponent::FollowTerrainHeightField()
    {
        if (!m_RegisteredEngine || !m_Field || !GetUseTerrainGround())
        {
            return;
        }

        auto heightField = m_RegisteredEngine->GetTerrainSystem().FindTerrain(m_GroundQueryX, m_GroundQueryZ);
        if (heightField.get() == m_GroundHeightField.get())
        {
            return;
        }

        m_GroundHeightField = std::move(heightField);
        auto& vegetation = m_RegisteredEngine->GetVegetation();
        vegetation.SetGroundHeightField(m_GroundHeightField);
        vegetation.PublishRenderData(m_RegisteredEngine->GetRenderWorld());
        LOG_INFO("GRASS_FIELD_GROUND path=%s ground=%s 草原の描画データに使う地面を更新しました",
                 m_RegisteredFieldPath.c_str(), m_GroundHeightField ? "terrain" : "flat");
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
        m_Field.reset();
        m_GroundSource.reset();
        m_GroundHeightField.reset();
        Component::EndPlay();
    }
} // namespace NorvesLib::Core::Component

// クック済み地形を登録し、区画に合わせて地表の穴の蓋を出し入れし、開閉に合わせて表示を切り替える。
#include "Component/TerrainComponent.h"

#include "Asset/AssetSystem.h"
#include "Asset/CookedMeshFormat.h"
#include "Asset/CookedTerrainFormat.h"
#include "Asset/CookedTextureFormat.h"
#include "Component/MegaGeometryComponent.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Rendering/CookedTextureUpload.h"
#include "Rendering/MegaGeometry/CookedMeshMegaMeshAdapter.h"
#include "Rendering/MegaGeometry/CookedMeshPageSource.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/RenderingCoordinator.h"
#include "Rendering/Terrain/TerrainMaterialDesc.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Component
{
    namespace
    {
        using TextureBytes = Asset::AssetBlob::ByteArray;
        constexpr uint32_t kTerrainLayerTextureMaxSize = 1024u;

        // 通し番号は区画と地表の穴の蓋の回収だけに使う。保存・Prefab・複製・ECS では通常の Entity として扱うため、
        // リフレクションを登録せず Entity::GetClass() を継承する。
        class TerrainTileEntity final : public Entity
        {
        public:
            TerrainTileEntity()
                : m_Serial(s_NextSerial++)
            {
                if (s_NextSerial == 0)
                {
                    ++s_NextSerial;
                }
            }

            TerrainTileEntity(const TerrainTileEntity&) = delete;
            TerrainTileEntity& operator=(const TerrainTileEntity&) = delete;

            uint64_t GetSerial() const { return m_Serial; }

        private:
            static inline uint64_t s_NextSerial = 1;
            const uint64_t m_Serial;
        };

        struct ScopedFlag
        {
            bool& Flag;
            bool Previous;

            explicit ScopedFlag(bool& flag) : Flag(flag), Previous(flag) { Flag = true; }
            ~ScopedFlag() { Flag = Previous; }
        };

        Container::TSharedPtr<Vegetation::ProtectionTerrainData> LoadProtectionRegions(
            const Asset::AssetSystem& assets, const Container::String& terrainPath)
        {
            try
            {
                const auto path = terrainPath + Asset::CookedTerrainFormatV0::ProtectionRegionListSuffix;
                const auto resolved = assets.ResolveAsset(path, Asset::AssetKind::Raw);
                if (!resolved.Succeeded())
                {
                    // Raw は登録が無い場合だけ、同じ論理パスのファイルも探す。
                    if (resolved.Source == Asset::AssetResolveSource::Loose &&
                        resolved.LooseReadStatus == Asset::AssetReadStatus::FileNotFound)
                    {
                        return {};
                    }
                    LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s 保護領域の一覧を読めません reason=%s",
                                path.c_str(), resolved.Reason.c_str());
                    return {};
                }

                Container::VariableArray<Vegetation::ProtectionRegion> regions;
                Container::AnsiString error;
                if (!Vegetation::ParseProtectionRegionList(resolved.Blob.GetSpan(), regions, error))
                {
                    LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s 保護領域の一覧に誤りがあります reason=%s",
                                path.c_str(), error.c_str());
                    return {};
                }
                if (regions.empty())
                {
                    return {};
                }

                // 途中で失敗した一覧を地図に残さないように、全件を登録してから返す。
                auto data = Container::MakeShared<Vegetation::ProtectionTerrainData>();
                for (const auto& region : regions)
                {
                    if (data->Regions.Add(region) == Vegetation::InvalidProtectionRegionId)
                    {
                        LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s 一覧の保護領域を登録できません", path.c_str());
                        return {};
                    }
                }
                return data;
            }
            catch (const std::exception& exception)
            {
                LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s 保護領域の一覧を準備できません reason=%s",
                            terrainPath.c_str(), exception.what());
                return {};
            }
        }

        Vegetation::ProtectionTerrainId AttachTerrainProtection(
            Vegetation::ProtectionMap& map, const Asset::AssetSystem& assets,
            const Container::String& terrainPath, const Asset::CookedTerrainData& terrain)
        {
            auto data = LoadProtectionRegions(assets, terrainPath);
            try
            {
                Vegetation::ProtectionStrengthGrid grid;
                const char* error = nullptr;
                if (!Vegetation::BuildProtectionStrengthGrid(terrain, grid, error))
                {
                    LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s reason=%s", terrainPath.c_str(), error);
                }
                if (!grid.Samples.empty())
                {
                    if (!data)
                    {
                        data = Container::MakeShared<Vegetation::ProtectionTerrainData>();
                    }
                    data->FreezeGrid = std::move(grid);
                }
                if (!data)
                {
                    return Vegetation::InvalidProtectionTerrainId;
                }

                const auto id = map.AttachTerrain(std::move(data));
                if (id == Vegetation::InvalidProtectionTerrainId)
                {
                    LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s 地形の保護を地図に登録できません",
                                terrainPath.c_str());
                }
                return id;
            }
            catch (const std::exception& exception)
            {
                LOG_WARNING("TERRAIN_COMPONENT_PROTECTION_SKIPPED path=%s 地形の保護を準備できません reason=%s",
                            terrainPath.c_str(), exception.what());
                return Vegetation::InvalidProtectionTerrainId;
            }
        }

        Vegetation::TrailBaseId AttachTerrainTrailBase(
            Vegetation::TrailField& field, const Container::String& terrainPath, const Asset::CookedTerrainData& terrain)
        {
            try
            {
                Vegetation::TrailBaseGrid grid;
                const char* error = nullptr;
                if (!Vegetation::BuildTrailBaseGrid(terrain, grid, error))
                {
                    LOG_WARNING("TERRAIN_COMPONENT_TRAIL_SKIPPED path=%s reason=%s", terrainPath.c_str(), error);
                    return 0;
                }
                if (grid.Samples.empty())
                {
                    return 0;
                }

                const auto id = field.AttachBase(Container::MakeShared<Vegetation::TrailBaseGrid>(std::move(grid)));
                if (id == 0)
                {
                    LOG_WARNING("TERRAIN_COMPONENT_TRAIL_SKIPPED path=%s reason=%s",
                                terrainPath.c_str(), "踏み跡の格子を登録できません");
                }
                return id;
            }
            catch (const std::exception& exception)
            {
                LOG_WARNING("TERRAIN_COMPONENT_TRAIL_SKIPPED path=%s reason=%s", terrainPath.c_str(), exception.what());
                return 0;
            }
        }

        struct CookedTerrainLayerTexture
        {
            Rendering::TextureHandle Handle = Rendering::TextureHandle::Invalid();
            uint32_t Width = 0;
            uint32_t Height = 0;
            bool bNormalTwoChannel = false;
        };

        uint8_t ToUnorm8(float value)
        {
            return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
        }

        uint8_t LinearToSrgb8(float value)
        {
            const float linear = std::clamp(value, 0.0f, 1.0f);
            const float srgb = linear <= 0.0031308f ? linear * 12.92f :
                1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
            return ToUnorm8(srgb);
        }

        Rendering::TextureHandle UploadTerrainTexture(
            RHI::IDevice* device, Rendering::TextureResources& textures,
            const Container::TSharedPtr<TextureBytes>& bytes, uint32_t width, uint32_t height,
            uint32_t layerCount, const Container::String& name)
        {
            Asset::CookedTextureData data;
            data.SourceBlob = Asset::AssetBlob::FromOwnedBytes(bytes);
            data.Width = width;
            data.Height = height;
            data.LayerCount = layerCount;
            data.MipCount = 1;
            data.PixelFormat = Asset::CookedTexturePixelFormat::RGBA8UNorm;
            data.ColorSpace = Asset::CookedTextureColorSpace::Linear;
            data.Mips.push_back({0, bytes->size(), width, height});
            auto uploaded = Rendering::CreateAndUploadCookedTexture(device, data, name);
            if (!uploaded.Succeeded())
            {
                LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED texture=%s status=%u テクスチャを作れません",
                            name.c_str(), static_cast<uint32_t>(uploaded.Status));
                return Rendering::TextureHandle::Invalid();
            }
            const auto handle = textures.RegisterExternalTexture(uploaded.Texture, name);
            if (!handle.IsValid())
            {
                LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED texture=%s テクスチャを登録できません", name.c_str());
            }
            return handle;
        }

        CookedTerrainLayerTexture LoadCookedTerrainLayerTexture(
            const Asset::AssetSystem& assets, RHI::IDevice* device, Rendering::TextureResources& textures,
            const Rendering::Terrain::TerrainMaterialDesc& desc, uint32_t layerCount,
            Container::AnsiString Rendering::Terrain::TerrainSurfaceLayer::* pathMember,
            const Container::String& name, bool bAlbedo)
        {
            for (uint32_t layer = 0; layer < layerCount; ++layer)
            {
                if ((desc.Layers[layer].*pathMember).empty())
                {
                    LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s layer=%u パスが空です",
                                name.c_str(), layer);
                    return {};
                }
            }

            try
            {
                Asset::CookedTextureData combined;
                auto bytes = Container::MakeShared<TextureBytes>();
                const uint32_t arrayLayers = std::max(2u, layerCount);
                uint32_t sourceWidth = 0;
                uint32_t sourceHeight = 0;
                uint32_t sourceMipCount = 0;
                uint32_t firstMip = 0;
                Asset::CookedTextureColorSpace sourceColorSpace = Asset::CookedTextureColorSpace::Linear;

                for (uint32_t layer = 0; layer < layerCount; ++layer)
                {
                    const auto& path = desc.Layers[layer].*pathMember;
                    const auto resolved = assets.ResolveAsset(path, Asset::AssetKind::Texture);
                    if (!resolved.UsedCooked())
                    {
                        LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s layer=%u path=%s status=%u reason=%s クック済みを読めません",
                                    name.c_str(), layer, path.c_str(), static_cast<uint32_t>(resolved.Status), resolved.Reason.c_str());
                        return {};
                    }
                    const auto parsed = Asset::ParseCookedTexture(resolved.Blob);
                    if (!parsed.Succeeded())
                    {
                        LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s layer=%u path=%s status=%u テクスチャを解析できません",
                                    name.c_str(), layer, path.c_str(), static_cast<uint32_t>(parsed.Status));
                        return {};
                    }

                    const auto& source = parsed.Texture;
                    if (source.LayerCount != 1 || source.Mips.size() != source.MipCount ||
                        (layer != 0 && (source.Width != sourceWidth || source.Height != sourceHeight ||
                                        source.MipCount != sourceMipCount || source.PixelFormat != combined.PixelFormat ||
                                        source.ColorSpace != sourceColorSpace)))
                    {
                        LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s layer=%u path=%s 形式・色空間・大きさ・段数または配列の層数が一致しません",
                                    name.c_str(), layer, path.c_str());
                        return {};
                    }

                    if (layer == 0)
                    {
                        sourceWidth = source.Width;
                        sourceHeight = source.Height;
                        sourceMipCount = source.MipCount;
                        sourceColorSpace = source.ColorSpace;
                        if (!bAlbedo && source.ColorSpace != Asset::CookedTextureColorSpace::Linear)
                        {
                            LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s path=%s 法線と ARM は線形の色空間が必要です",
                                        name.c_str(), path.c_str());
                            return {};
                        }
                        if (bAlbedo && source.ColorSpace == Asset::CookedTextureColorSpace::SRGB &&
                            source.PixelFormat == Asset::CookedTexturePixelFormat::BC3)
                        {
                            LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s path=%s BC3 の sRGB をシェーダーで線形に戻せません",
                                        name.c_str(), path.c_str());
                            return {};
                        }
                        while (firstMip < source.MipCount &&
                               (source.Mips[firstMip].Width > kTerrainLayerTextureMaxSize ||
                                source.Mips[firstMip].Height > kTerrainLayerTextureMaxSize))
                        {
                            ++firstMip;
                        }
                        if (firstMip == source.MipCount)
                        {
                            LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s path=%s 上限以下のミップがありません",
                                        name.c_str(), path.c_str());
                            return {};
                        }

                        combined.Width = source.Mips[firstMip].Width;
                        combined.Height = source.Mips[firstMip].Height;
                        combined.LayerCount = arrayLayers;
                        combined.MipCount = source.MipCount - firstMip;
                        combined.PixelFormat = source.PixelFormat;
                        combined.ColorSpace = bAlbedo ? Asset::CookedTextureColorSpace::Linear : source.ColorSpace;
                        size_t totalBytes = 0;
                        for (uint32_t mip = firstMip; mip < source.MipCount; ++mip)
                        {
                            const auto& sourceMip = source.Mips[mip];
                            uint64_t rowBytes = 0;
                            uint64_t rowCount = 0;
                            const size_t maxSize = std::numeric_limits<size_t>::max();
                            if (!Asset::ComputeCookedTextureMipLayout(source.PixelFormat, sourceMip.Width, sourceMip.Height,
                                                                      rowBytes, rowCount) ||
                                rowBytes == 0 || rowCount > maxSize / rowBytes ||
                                rowBytes * rowCount > maxSize / arrayLayers)
                            {
                                LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s path=%s ミップの大きさを扱えません",
                                            name.c_str(), path.c_str());
                                return {};
                            }
                            const size_t mipBytes = static_cast<size_t>(rowBytes * rowCount) * arrayLayers;
                            if (mipBytes > maxSize - totalBytes)
                            {
                                LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s path=%s 配列の大きさを扱えません",
                                            name.c_str(), path.c_str());
                                return {};
                            }
                            combined.Mips.push_back({totalBytes, mipBytes, sourceMip.Width, sourceMip.Height});
                            totalBytes += mipBytes;
                        }
                        bytes->resize(totalBytes);
                    }

                    for (uint32_t mip = 0; mip < combined.MipCount; ++mip)
                    {
                        const auto& sourceMip = source.Mips[firstMip + mip];
                        const auto& targetMip = combined.Mips[mip];
                        const auto mipBytes = source.GetMipBytes(firstMip + mip);
                        const size_t layerBytes = targetMip.DataSize / arrayLayers;
                        if (sourceMip.Width != targetMip.Width || sourceMip.Height != targetMip.Height ||
                            mipBytes.size() != layerBytes || mipBytes.data() == nullptr)
                        {
                            LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s layer=%u path=%s mip=%u ミップの並びが一致しません",
                                        name.c_str(), layer, path.c_str(), firstMip + mip);
                            return {};
                        }
                        uint8_t* target = bytes->data() + targetMip.DataOffset + layerBytes * layer;
                        std::memcpy(target, mipBytes.data(), layerBytes);
                        if (layerCount == 1)
                        {
                            std::memcpy(target + layerBytes, mipBytes.data(), layerBytes);
                        }
                    }
                }

                combined.SourceBlob = Asset::AssetBlob::FromOwnedBytes(bytes);
                const auto uploaded = Rendering::CreateAndUploadCookedTexture(device, combined, name);
                if (!uploaded.Succeeded())
                {
                    LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s status=%u 配列テクスチャを作れません",
                                name.c_str(), static_cast<uint32_t>(uploaded.Status));
                    return {};
                }
                const auto handle = textures.RegisterExternalTexture(uploaded.Texture, name);
                if (!handle.IsValid())
                {
                    LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s 配列テクスチャを登録できません", name.c_str());
                    return {};
                }
                return {handle, combined.Width, combined.Height, combined.PixelFormat == Asset::CookedTexturePixelFormat::BC5};
            }
            catch (const std::exception& exception)
            {
                LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s クック済みの配列を作れません: %s",
                            name.c_str(), exception.what());
                return {};
            }
            catch (...)
            {
                LOG_WARNING("TERRAIN_COMPONENT_LAYER_PLACEHOLDER texture=%s クック済みの配列を作れません", name.c_str());
                return {};
            }
        }
    }

    IMPLEMENT_CLASS(TerrainComponent, Component)

    TerrainComponent::TerrainComponent()
        : Component()
    {
        SetDefaults();
    }

    TerrainComponent::TerrainComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    TerrainComponent::TerrainComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    TerrainComponent::~TerrainComponent()
    {
    }

    void TerrainComponent::SetDefaults()
    {
        SetBaseColor(0.30f, 0.27f, 0.22f);
        SetRoughness(0.9f);
        SetCastShadow(true);
        SetTilesPerFrame(2u);
        SetTickEnabled(false);
    }

    void TerrainComponent::BeginPlay()
    {
        if (bBegunPlay)
        {
            return;
        }
        Component::BeginPlay();

        Entity* owner = GetOwner();
        World* world = owner ? owner->GetWorld() : nullptr;
        if (!Engine::GEngine || !world)
        {
            m_bLoadFailed = true;
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED エンジンまたは所有者の World がありません");
            return;
        }
        m_TerrainSystem = &Engine::GEngine->GetTerrainSystem();
        m_ProtectionMap = &Engine::GEngine->GetVegetation().GetProtectionMap();
        m_TrailField = &Engine::GEngine->GetVegetation().GetTrailField();
        m_RenderResources = &Engine::GEngine->GetRenderResources();

        if (!world->FindComponentTick(StaticClass()))
        {
            ComponentTickRegistration tick;
            tick.Name = "Terrain.PlaceTiles";
            tick.Run = [](Component& component, float)
            { static_cast<TerrainComponent&>(component).PlacePendingTiles(); };
            tick.Writes.push_back(Ecs::EcsColumnInfoOf<Ecs::EcsLocalTransform>().Type);
            world->RegisterComponentTick(StaticClass(), tick);
        }
        SetTickEnabled(true);
    }

    bool TerrainComponent::GetTerrainBoundsXZ(float& outMinX, float& outMinZ, float& outMaxX, float& outMaxZ) const
    {
        Math::AABB bounds;
        if (!m_TerrainHandle.IsValid() || !m_HeightField || !m_HeightField->GetBounds(bounds))
        {
            return false;
        }
        for (const auto& outer : m_OuterTerrains)
        {
            Math::AABB outerBounds;
            if (!outer.HeightField || !outer.HeightField->GetBounds(outerBounds))
            {
                return false;
            }
            bounds.Min.x = std::min(bounds.Min.x, outerBounds.Min.x);
            bounds.Min.z = std::min(bounds.Min.z, outerBounds.Min.z);
            bounds.Max.x = std::max(bounds.Max.x, outerBounds.Max.x);
            bounds.Max.z = std::max(bounds.Max.z, outerBounds.Max.z);
        }
        outMinX = bounds.Min.x;
        outMinZ = bounds.Min.z;
        outMaxX = bounds.Max.x;
        outMaxZ = bounds.Max.z;
        return true;
    }

    void TerrainComponent::DetachProtectionAndTrailBase()
    {
        if (m_ProtectionId != Vegetation::InvalidProtectionTerrainId)
        {
            m_ProtectionMap->DetachTerrain(m_ProtectionId);
            m_ProtectionId = Vegetation::InvalidProtectionTerrainId;
        }
        if (m_TrailBaseId != 0)
        {
            m_TrailField->DetachBase(m_TrailBaseId);
            m_TrailBaseId = 0;
        }
    }

    bool TerrainComponent::LoadTerrain()
    {
        DetachProtectionAndTrailBase();
        auto assetSystem = m_TerrainSystem->GetAssetSystem();
        if (!assetSystem)
        {
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED 地形を読む資産システムがありません");
            return false;
        }

        const Container::String terrainPath = GetTerrainPath();
        const auto resolved = assetSystem->ResolveAsset(terrainPath, Asset::AssetKind::World);
        if (!resolved.UsedCooked())
        {
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED path=%s クック済み地形を読めません", terrainPath.c_str());
            return false;
        }
        const auto parsed = Asset::ParseCookedTerrain(resolved.Blob);
        if (!parsed.Succeeded())
        {
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED path=%s status=%u 地形を解析できません",
                        terrainPath.c_str(), static_cast<uint32_t>(parsed.Status));
            return false;
        }
        const uint64_t tileCount = static_cast<uint64_t>(parsed.Terrain.TileCountX) * parsed.Terrain.TileCountZ;
        if (tileCount == 0 || tileCount > std::numeric_limits<uint32_t>::max())
        {
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED 区画の数が扱える範囲にありません");
            return false;
        }
        Container::AnsiString error;
        auto heightField = Rendering::Terrain::TerrainHeightField::CreateFromCookedTerrain(parsed.Terrain, error);
        if (!heightField)
        {
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED path=%s 高さ場を作れません: %s",
                        terrainPath.c_str(), error.c_str());
            return false;
        }
        const auto handle = m_TerrainSystem->RegisterTerrain(heightField);
        if (!handle.IsValid())
        {
            LOG_WARNING("TERRAIN_COMPONENT_SKIPPED 高さ場を登録できません");
            return false;
        }

        m_AssetSystem = assetSystem;
        m_HeightField = heightField;
        m_TerrainHandle = handle;

        bool bOuterReady = false;
        if (parsed.Terrain.bHasOuterRing)
        {
            if (parsed.Terrain.OuterTiles.empty() ||
                parsed.Terrain.OuterTiles.size() > std::numeric_limits<uint32_t>::max() - tileCount)
            {
                LOG_WARNING("TERRAIN_COMPONENT_OUTER_SKIPPED 外周の区画数が扱える範囲にありません");
            }
            else
            {
                try
                {
                    Container::VariableArray<Container::TSharedPtr<const Rendering::Terrain::TerrainHeightField>> strips;
                    Container::AnsiString outerError;
                    if (!Rendering::Terrain::TerrainHeightField::CreateOuterRingStripsFromCookedTerrain(
                            parsed.Terrain, strips, outerError))
                    {
                        LOG_WARNING("TERRAIN_COMPONENT_OUTER_SKIPPED 外周の高さ場を作れません: %s", outerError.c_str());
                    }
                    else if (strips.empty())
                    {
                        LOG_WARNING("TERRAIN_COMPONENT_OUTER_SKIPPED 外周の高さ場の帯がありません");
                    }
                    else
                    {
                        // 登録後に配列の確保で失敗しても、ハンドルを失わないよう先に確保する。
                        m_OuterTerrains.reserve(strips.size());
                        m_Tiles.reserve(static_cast<size_t>(tileCount + parsed.Terrain.OuterTiles.size()));
                        for (const auto& strip : strips)
                        {
                            const auto outerHandle = m_TerrainSystem->RegisterTerrain(strip);
                            if (!outerHandle.IsValid())
                            {
                                LOG_WARNING("TERRAIN_COMPONENT_OUTER_SKIPPED 外周の高さ場を登録できません");
                                break;
                            }
                            m_OuterTerrains.push_back({outerHandle, strip});
                        }
                        bOuterReady = m_OuterTerrains.size() == strips.size();
                    }
                }
                catch (const std::exception& exception)
                {
                    LOG_WARNING("TERRAIN_COMPONENT_OUTER_SKIPPED 外周を準備できません: %s", exception.what());
                }
                catch (...)
                {
                    LOG_WARNING("TERRAIN_COMPONENT_OUTER_SKIPPED 外周を準備できません");
                }
                if (!bOuterReady)
                {
                    ReleaseOuterTerrains();
                }
            }
        }

        LoadSplatMaterial(*heightField, bOuterReady);
        Rendering::Terrain::TerrainPuddleRenderData puddleData{};
        puddleData.SplatArrayTexture = m_Splat.SplatArrayTexture;
        puddleData.SplatMinXZ[0] = m_Splat.SplatMinXZ[0];
        puddleData.SplatMinXZ[1] = m_Splat.SplatMinXZ[1];
        puddleData.SplatMaxXZ[0] = m_Splat.SplatMaxXZ[0];
        puddleData.SplatMaxXZ[1] = m_Splat.SplatMaxXZ[1];
        puddleData.bValid = m_Splat.bEnabled && m_Splat.SplatArrayTexture.IsValid();
        m_TerrainSystem->SetPuddleRenderData(m_TerrainHandle, puddleData);
        m_TileCountX = parsed.Terrain.TileCountX;
        m_TileCountZ = parsed.Terrain.TileCountZ;
        m_TileCells = parsed.Terrain.TileCells;
        m_Tiles.reserve(static_cast<size_t>(tileCount));
        for (uint32_t z = 0; z < parsed.Terrain.TileCountZ; ++z)
        {
            for (uint32_t x = 0; x < parsed.Terrain.TileCountX; ++x)
            {
                m_Tiles.push_back({x, z});
            }
        }
        if (bOuterReady)
        {
            for (const auto& tile : parsed.Terrain.OuterTiles)
            {
                m_Tiles.push_back({tile.TileX, tile.TileZ, true});
            }
        }

        BuildSurfaceHoleLids();
        m_PlacedTiles.resize(m_Tiles.size() + m_Lids.size());

        // 読み込みに失敗した地形の保護や踏み跡が残らないように、地形の準備が終わってから登録する。
        m_ProtectionId = AttachTerrainProtection(*m_ProtectionMap, *assetSystem, terrainPath, parsed.Terrain);
        m_TrailBaseId = AttachTerrainTrailBase(*m_TrailField, terrainPath, parsed.Terrain);
        return true;
    }

    void TerrainComponent::BuildSurfaceHoleLids()
    {
        const auto holes = m_HeightField->GetSurfaceHoles();
        if (holes.empty())
        {
            return;
        }

        // 同じ区画が何行にも現れるので、最後にその区画を記録した地表の穴の番号を覚えておく。
        Container::VariableArray<uint32_t> lastHole(m_TileCountX * m_TileCountZ, Rendering::Terrain::kInvalidTerrainHoleId);
        m_Lids.reserve(holes.size());
        for (const auto& hole : holes)
        {
            auto& lid = m_Lids.emplace_back();
            lid.HoleId = hole.Id;
            lid.LogicalPath = hole.LidLogicalPath;
            for (const auto& span : hole.Spans)
            {
                // 同じ行の連続した升目なので、両端の区画番号の間をすべて通る。
                const uint32_t first = m_HeightField->GetCellTileId(span.CellX, span.CellZ);
                const uint32_t last = m_HeightField->GetCellTileId(span.CellX + span.CellCount - 1u, span.CellZ);
                for (uint32_t tileId = first; tileId <= last; ++tileId)
                {
                    if (lastHole[tileId] != hole.Id)
                    {
                        lid.TileIds.push_back(tileId);
                        lastHole[tileId] = hole.Id;
                    }
                }
            }
        }
    }

    bool TerrainComponent::CanAccessSurfaceHoles() const
    {
        const Entity* owner = GetOwner();
        return !m_Lids.empty() && !m_bEndingPlay && !m_bDetaching && !IsPendingDestroy() &&
               owner && !owner->IsPendingDestroy();
    }

    bool TerrainComponent::SetHoleOpen(uint32_t holeId, bool bOpen)
    {
        if (!CanAccessSurfaceHoles() || !m_TerrainSystem->SetHoleOpen(m_TerrainHandle, holeId, bOpen))
        {
            return false;
        }

        for (size_t i = 0; i < m_Lids.size(); ++i)
        {
            if (m_Lids[i].HoleId != holeId)
            {
                continue;
            }
            const auto& placed = m_PlacedTiles[m_Tiles.size() + i];
            if (Entity* child = placed.bPlaced ? FindTileChild(placed.ChildSerial) : nullptr)
            {
                if (auto* mesh = child->GetComponent<MegaGeometryComponent>())
                {
                    mesh->SetVisible(!bOpen);
                }
            }
            break;
        }
        return true;
    }

    bool TerrainComponent::IsHoleOpen(uint32_t holeId) const
    {
        return CanAccessSurfaceHoles() && m_TerrainSystem->IsHoleOpen(m_TerrainHandle, holeId);
    }

    void TerrainComponent::LoadSplatMaterial(
        const Rendering::Terrain::TerrainHeightField& heightField, bool bNeedsOuterMaterial)
    {
        const Container::String tablePath = GetLayerTablePath();
        const uint32_t sourceLayerCount = heightField.GetSplatLayerCount();
        if (tablePath.empty() || sourceLayerCount == 0)
        {
            return;
        }

        Rendering::Terrain::TerrainMaterialDesc desc;
        Container::AnsiString error;
        if (!Rendering::Terrain::LoadTerrainMaterialDesc(
                Container::AnsiStringView(tablePath.data(), tablePath.size()), heightField, desc, error))
        {
            LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED path=%s 層の表を読めません: %s", tablePath.c_str(), error.c_str());
            return;
        }
        if (!Engine::GEngine)
        {
            return;
        }

        // 足元の照会が表の表面名を使えるよう、描画デバイスの有無にかかわらず地形の provider に結ぶ。
        auto& provider = Engine::GEngine->GetTerrainSurfaceProvider();
        if (!provider.SetLayerSurfaceNames(m_HeightField, desc))
        {
            LOG_WARNING("TERRAIN_COMPONENT_SURFACE_NAMES_SKIPPED path=%s 主地形に層の表面名を結べません", tablePath.c_str());
        }
        for (const auto& outer : m_OuterTerrains)
        {
            if (outer.HeightField && outer.HeightField->GetSplatLayerCount() == sourceLayerCount &&
                !provider.SetLayerSurfaceNames(outer.HeightField, desc))
            {
                LOG_WARNING("TERRAIN_COMPONENT_SURFACE_NAMES_SKIPPED path=%s 外周の帯に層の表面名を結べません", tablePath.c_str());
            }
        }

        if (bNeedsOuterMaterial)
        {
            const auto layout = heightField.GetGridLayout();
            const auto weights = heightField.GetSplatWeights();
            const uint64_t vertexCount = static_cast<uint64_t>(layout.Columns) * layout.Rows;
            if (sourceLayerCount <= Rendering::MegaGeometry::MegaTerrainSplatMaxLayers &&
                desc.Layers.size() == sourceLayerCount && vertexCount > 0 &&
                vertexCount <= std::numeric_limits<size_t>::max() / sourceLayerCount &&
                weights.size() == static_cast<size_t>(vertexCount) * sourceLayerCount)
            {
                double layerWeights[Rendering::MegaGeometry::MegaTerrainSplatMaxLayers] = {};
                for (size_t vertex = 0; vertex < static_cast<size_t>(vertexCount); ++vertex)
                {
                    for (uint32_t layer = 0; layer < sourceLayerCount; ++layer)
                    {
                        layerWeights[layer] += weights[vertex * sourceLayerCount + layer];
                    }
                }
                double totalWeight = 0.0;
                double color[3] = {};
                double roughness = 0.0;
                for (uint32_t layer = 0; layer < sourceLayerCount; ++layer)
                {
                    const double weight = layerWeights[layer];
                    totalWeight += weight;
                    for (uint32_t channel = 0; channel < 3; ++channel)
                    {
                        color[channel] += weight * desc.Layers[layer].PlaceholderColor[channel];
                    }
                    roughness += weight * desc.Layers[layer].PlaceholderRoughness;
                }
                if (totalWeight > 0.0)
                {
                    for (uint32_t channel = 0; channel < 3; ++channel)
                    {
                        m_OuterBaseColor[channel] = static_cast<float>(color[channel] / totalWeight);
                    }
                    m_OuterRoughness = static_cast<float>(roughness / totalWeight);
                    m_bHasOuterMaterial = true;
                }
            }
        }
        const auto device = Engine::GEngine->GetRenderWorld().GetRenderingCoordinator().GetDevice();
        if (!device)
        {
            LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED path=%s 描画デバイスがありません", tablePath.c_str());
            return;
        }

        const auto layout = heightField.GetGridLayout();
        const auto weights = heightField.GetSplatWeights();
        const auto puddlePotential = heightField.GetPuddlePotential();
        const uint64_t vertexCount64 = static_cast<uint64_t>(layout.Columns) * layout.Rows;
        const uint32_t layerCount = static_cast<uint32_t>(
            std::min(desc.Layers.size(), static_cast<size_t>(Rendering::MegaGeometry::MegaTerrainSplatMaxLayers)));
        if (layout.Columns == 0 || layout.Rows == 0 || sourceLayerCount > Rendering::MegaGeometry::MegaTerrainSplatMaxLayers ||
            layerCount == 0 || vertexCount64 > std::numeric_limits<uint32_t>::max() / 4u ||
            vertexCount64 > std::numeric_limits<size_t>::max() / 12u ||
            weights.size() != vertexCount64 * sourceLayerCount ||
            (!puddlePotential.empty() && puddlePotential.size() != vertexCount64))
        {
            LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED path=%s スプラットの格子または層が不正です", tablePath.c_str());
            return;
        }

        try
        {
            const size_t vertexCount = static_cast<size_t>(vertexCount64);
            auto splatBytes = Container::MakeShared<TextureBytes>();
            splatBytes->resize(vertexCount * 12u);
            std::memset(splatBytes->data(), 0, splatBytes->size());
            for (size_t vertex = 0; vertex < vertexCount; ++vertex)
            {
                for (uint32_t layer = 0; layer < sourceLayerCount; ++layer)
                {
                    const size_t target = static_cast<size_t>(layer / 4u) * vertexCount * 4u + vertex * 4u + layer % 4u;
                    (*splatBytes)[target] = weights[vertex * sourceLayerCount + layer];
                }
            }

            // 3 枚目の R に頂点ごとの凹み度を置き、他の成分は 0 のままにする。
            for (size_t vertex = 0; vertex < puddlePotential.size(); ++vertex)
            {
                (*splatBytes)[vertexCount * 8u + vertex * 4u] = puddlePotential[vertex];
            }

            constexpr uint32_t textureSide = 4u;
            constexpr size_t pixelsPerLayer = textureSide * textureSide;
            const uint32_t arrayLayers = std::max(2u, layerCount);
            auto albedoBytes = Container::MakeShared<TextureBytes>();
            auto normalBytes = Container::MakeShared<TextureBytes>();
            auto armBytes = Container::MakeShared<TextureBytes>();
            albedoBytes->resize(static_cast<size_t>(arrayLayers) * pixelsPerLayer * 4u);
            normalBytes->resize(albedoBytes->size());
            armBytes->resize(albedoBytes->size());
            for (uint32_t layer = 0; layer < arrayLayers; ++layer)
            {
                const auto& source = desc.Layers[layer < layerCount ? layer : 0];
                const uint8_t albedo[4] = {LinearToSrgb8(source.PlaceholderColor[0]),
                                           LinearToSrgb8(source.PlaceholderColor[1]),
                                           LinearToSrgb8(source.PlaceholderColor[2]), 255u};
                const uint8_t normal[4] = {128u, 128u, 255u, 255u};
                const uint8_t arm[4] = {255u, ToUnorm8(source.PlaceholderRoughness), 0u, 128u};
                for (size_t pixel = 0; pixel < pixelsPerLayer; ++pixel)
                {
                    const size_t offset = (static_cast<size_t>(layer) * pixelsPerLayer + pixel) * 4u;
                    std::memcpy(albedoBytes->data() + offset, albedo, sizeof(albedo));
                    std::memcpy(normalBytes->data() + offset, normal, sizeof(normal));
                    std::memcpy(armBytes->data() + offset, arm, sizeof(arm));
                }
            }

            auto& textures = m_RenderResources->Textures();
            m_Splat.SplatArrayTexture = UploadTerrainTexture(device.get(), textures, splatBytes,
                layout.Columns, layout.Rows, 3u, "TerrainSplatWeights");
            if (m_Splat.SplatArrayTexture.IsValid())
            {
                m_Splat.AlbedoArrayTexture = UploadTerrainTexture(device.get(), textures, albedoBytes,
                    textureSide, textureSide, arrayLayers, "TerrainLayerAlbedo");
            }
            if (m_Splat.AlbedoArrayTexture.IsValid())
            {
                m_Splat.NormalArrayTexture = UploadTerrainTexture(device.get(), textures, normalBytes,
                    textureSide, textureSide, arrayLayers, "TerrainLayerNormal");
            }
            if (m_Splat.NormalArrayTexture.IsValid())
            {
                m_Splat.ArmArrayTexture = UploadTerrainTexture(device.get(), textures, armBytes,
                    textureSide, textureSide, arrayLayers, "TerrainLayerArm");
            }
            if (!m_Splat.ArmArrayTexture.IsValid())
            {
                ReleaseSplatTextures();
                return;
            }

            // 4K の BC7 は 1 枚 20 MB 超。5 層×3 種類では 300 MB 超を同期で読み、数秒以上止まることがある。
            using Rendering::Terrain::TerrainSurfaceLayer;
            const auto albedo = LoadCookedTerrainLayerTexture(*m_AssetSystem, device.get(), textures, desc, layerCount,
                &TerrainSurfaceLayer::AlbedoPath, "TerrainLayerAlbedoCooked", true);
            if (albedo.Handle.IsValid())
            {
                textures.ReleaseTexture(m_Splat.AlbedoArrayTexture);
                m_Splat.AlbedoArrayTexture = albedo.Handle;
            }
            const auto normal = LoadCookedTerrainLayerTexture(*m_AssetSystem, device.get(), textures, desc, layerCount,
                &TerrainSurfaceLayer::NormalPath, "TerrainLayerNormalCooked", false);
            if (normal.Handle.IsValid())
            {
                textures.ReleaseTexture(m_Splat.NormalArrayTexture);
                m_Splat.NormalArrayTexture = normal.Handle;
            }
            const auto arm = LoadCookedTerrainLayerTexture(*m_AssetSystem, device.get(), textures, desc, layerCount,
                &TerrainSurfaceLayer::ArmPath, "TerrainLayerArmCooked", false);
            if (arm.Handle.IsValid())
            {
                textures.ReleaseTexture(m_Splat.ArmArrayTexture);
                m_Splat.ArmArrayTexture = arm.Handle;
            }

            m_Splat.LayerCount = layerCount;
            m_Splat.bNormalTwoChannel = normal.Handle.IsValid() && normal.bNormalTwoChannel;
            m_Splat.SplatMinXZ[0] = static_cast<float>(layout.FirstX - 0.5 * layout.Spacing);
            m_Splat.SplatMinXZ[1] = static_cast<float>(layout.FirstZ - 0.5 * layout.Spacing);
            m_Splat.SplatMaxXZ[0] = static_cast<float>(layout.FirstX - 0.5 * layout.Spacing + layout.Columns * layout.Spacing);
            m_Splat.SplatMaxXZ[1] = static_cast<float>(layout.FirstZ - 0.5 * layout.Spacing + layout.Rows * layout.Spacing);
            m_Splat.CliffLayer = desc.CliffLayer;
            m_Splat.CliffSlopeDegrees[0] = desc.CliffSlopeDegrees[0];
            m_Splat.CliffSlopeDegrees[1] = desc.CliffSlopeDegrees[1];
            m_Splat.HeightBlendDepth = desc.HeightBlendDepth;
            m_Splat.UvRotationWavelength = desc.UvRotationWavelength;
            m_Splat.UvRotationDegrees = desc.UvRotationDegrees;
            for (uint32_t layer = 0; layer < layerCount; ++layer)
            {
                const auto& source = desc.Layers[layer];
                auto& target = m_Splat.Layers[layer];
                target.TileMeters = source.TileMeters;
                target.Wettability = source.Wettability;
                size_t nameBytes = std::min(source.SurfaceName.size(), sizeof(target.SurfaceName) - 1u);
                // UTF-8 の途中で切らず、配列の末尾に必ず終端を置く。
                while (nameBytes > 0 && nameBytes < source.SurfaceName.size() &&
                       (static_cast<uint8_t>(source.SurfaceName[nameBytes]) & 0xC0u) == 0x80u)
                {
                    --nameBytes;
                }
                std::memcpy(target.SurfaceName, source.SurfaceName.data(), nameBytes);
                target.SurfaceName[nameBytes] = '\0';
            }
            m_Splat.bEnabled = true;
            char albedoSource[48] = "placeholder";
            char normalSource[48] = "placeholder";
            char armSource[48] = "placeholder";
            if (albedo.Handle.IsValid())
            {
                std::snprintf(albedoSource, sizeof(albedoSource), "cooked:%ux%u", albedo.Width, albedo.Height);
            }
            if (normal.Handle.IsValid())
            {
                std::snprintf(normalSource, sizeof(normalSource), "cooked:%ux%u", normal.Width, normal.Height);
            }
            if (arm.Handle.IsValid())
            {
                std::snprintf(armSource, sizeof(armSource), "cooked:%ux%u", arm.Width, arm.Height);
            }
            LOG_INFO("TERRAIN_COMPONENT_LAYERS path=%s layers=%u albedo=%s normal=%s arm=%s",
                     tablePath.c_str(), layerCount, albedoSource, normalSource, armSource);
        }
        catch (const std::exception& exception)
        {
            ReleaseSplatTextures();
            LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED path=%s 材質を作れません: %s", tablePath.c_str(), exception.what());
        }
        catch (...)
        {
            ReleaseSplatTextures();
            LOG_WARNING("TERRAIN_COMPONENT_LAYERS_SKIPPED path=%s 材質を作れません", tablePath.c_str());
        }
    }

    void TerrainComponent::ReleaseSplatTextures()
    {
        if (m_TerrainSystem && m_TerrainHandle.IsValid())
        {
            m_TerrainSystem->SetPuddleRenderData(m_TerrainHandle, {});
        }
        if (m_RenderResources)
        {
            auto& textures = m_RenderResources->Textures();
            const Rendering::TextureHandle handles[] = {m_Splat.AlbedoArrayTexture, m_Splat.NormalArrayTexture,
                                                         m_Splat.ArmArrayTexture, m_Splat.SplatArrayTexture};
            for (const auto handle : handles)
            {
                if (handle.IsValid())
                {
                    textures.ReleaseTexture(handle);
                }
            }
        }
        m_Splat = {};
    }

    void TerrainComponent::ReleaseOuterTerrains()
    {
        if (m_TerrainSystem)
        {
            for (const auto& outer : m_OuterTerrains)
            {
                m_TerrainSystem->UnregisterTerrain(outer.Handle);
            }
        }
        m_OuterTerrains.clear();
    }

    void TerrainComponent::PlacePendingTiles()
    {
        if (!bBegunPlay || !m_TerrainSystem || m_bLoadFailed)
        {
            return;
        }
        if (!m_TerrainHandle.IsValid())
        {
            if (GetTerrainPath().empty())
            {
                return;
            }
            if (!LoadTerrain())
            {
                m_bLoadFailed = true;
                SetTickEnabled(false);
                return;
            }
            if (m_bTileStreaming)
            {
                for (uint32_t z = 0; z < m_TileCountZ; ++z)
                {
                    for (uint32_t x = 0; x < m_TileCountX; ++x)
                    {
                        m_TerrainSystem->SetTileResident(GetTileIdAt(x, z), false);
                    }
                }
                const uint32_t nearTileCount = m_TileCountX * m_TileCountZ;
                LOG_INFO("TERRAIN_COMPONENT_STREAMING tiles=%u", nearTileCount);
                if (nearTileCount == GetTileCount())
                {
                    SetTickEnabled(false);
                    return;
                }
                // 近景の区画は流し込みが出し入れする。外周の遠景はどこからも見えるので、後ろの外周だけを予算で置く。
                m_NextTile = nearTileCount;
            }
        }
        const uint32_t configuredBudget = GetTilesPerFrame();
        const uint32_t budget = configuredBudget == 0 ? 1u : configuredBudget;
        for (uint32_t processed = 0; processed < budget && m_NextTile < GetTileCount(); ++processed)
        {
            const uint32_t record = m_NextTile;
            if (!m_PlacedTiles[record].bPlaced)
            {
                PlaceTile(m_Tiles[record], record);
                if (!m_TerrainHandle.IsValid())
                {
                    return;
                }
            }
            ++m_NextTile;
        }
        if (IsFullyPlaced())
        {
            SetTickEnabled(false);
            LOG_INFO("TERRAIN_COMPONENT tiles=%u placed=%u", GetTileCount(), GetPlacedTileCount());
        }
    }

    bool TerrainComponent::PlaceTile(const TileCoordinate& tile, uint32_t record)
    {
        Entity* owner = GetOwner();
        World* world = owner ? owner->GetWorld() : nullptr;
        if (!world || m_bEndingPlay || m_bDetaching)
        {
            return false;
        }
        if (m_PlacedTiles[record].bPlaced)
        {
            return true;
        }

        char suffix[64];
        std::snprintf(suffix, sizeof(suffix), "%u_%u.generated", tile.X, tile.Z);
        Container::String logicalPath = GetTilePathPrefix();
        if (tile.bOuter)
        {
            logicalPath += "outer_";
        }
        logicalPath += suffix;
        if (!PlaceMesh(record, logicalPath))
        {
            return false;
        }
        ++m_PlacedTileCount;
        if (!tile.bOuter)
        {
            for (size_t i = 0; i < m_Lids.size(); ++i)
            {
                const size_t lidRecord = m_Tiles.size() + i;
                const auto& lid = m_Lids[i];
                if (!m_PlacedTiles[lidRecord].bPlaced &&
                    std::find(lid.TileIds.begin(), lid.TileIds.end(), record) != lid.TileIds.end())
                {
                    // 作成途中の子を外す通知で、区画自体が外れる場合がある。
                    if (!PlaceMesh(lidRecord, lid.LogicalPath) &&
                        (record >= m_Tiles.size() || !m_PlacedTiles[record].bPlaced))
                    {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    bool TerrainComponent::PlaceMesh(size_t record, const Container::String& logicalPath)
    {
        Entity* owner = GetOwner();
        World* world = owner ? owner->GetWorld() : nullptr;
        if (!world || m_bEndingPlay || m_bDetaching)
        {
            return false;
        }
        const bool bLid = record >= m_Tiles.size();
        const uint32_t holeId = bLid ? m_Lids[record - m_Tiles.size()].HoleId : Rendering::Terrain::kInvalidTerrainHoleId;
        const auto skip = [&](const char* reason)
        {
            if (bLid)
            {
                LOG_WARNING("TERRAIN_COMPONENT_LID_SKIPPED path=%s id=%u reason=%s", logicalPath.c_str(), holeId, reason);
            }
            else
            {
                LOG_WARNING("TERRAIN_COMPONENT_TILE_SKIPPED path=%s %s", logicalPath.c_str(), reason);
            }
            return false;
        };
        const auto resolved = m_AssetSystem->ResolveAsset(logicalPath, Asset::AssetKind::Model);
        if (!resolved.UsedCooked())
        {
            return skip(bLid ? "地表の穴の蓋のメッシュを読めません" : "区画のメッシュを読めません");
        }
        const auto parsed = Asset::ParseCookedMesh(resolved.Blob);
        if (!parsed.Succeeded())
        {
            if (bLid)
            {
                return skip("地表の穴の蓋のメッシュを解析できません");
            }
            LOG_WARNING("TERRAIN_COMPONENT_TILE_SKIPPED path=%s status=%u 区画のメッシュを解析できません",
                        logicalPath.c_str(), static_cast<uint32_t>(parsed.Status));
            return false;
        }
        Rendering::MegaGeometry::MegaMeshCreateInfo createInfo;
        if (!Rendering::MegaGeometry::BuildMegaMeshCreateInfoFromCookedMesh(parsed.Mesh, createInfo))
        {
            return skip("MegaMesh の入力を作れません");
        }
        Asset::AssetCookedRange pageRange;
        if (parsed.Mesh.Pages.size() >= 2 && Asset::AssetSystem::TryMakeCookedRange(resolved, pageRange))
        {
            createInfo.PageSource = Rendering::MegaGeometry::MakeCookedMeshPageSource(
                parsed.Mesh, m_AssetSystem->GetCookedFileReader(), pageRange.Request, pageRange.BaseOffset);
        }
        GetBaseColor(createInfo.Material.BaseColor[0], createInfo.Material.BaseColor[1], createInfo.Material.BaseColor[2]);
        createInfo.Material.Roughness = GetRoughness();
        createInfo.Material.Metallic = 0.0f;
        createInfo.Material.TerrainBlend.bTerrainSurface = true;
        if (!bLid && m_Tiles[record].bOuter)
        {
            if (m_bHasOuterMaterial)
            {
                for (uint32_t channel = 0; channel < 3; ++channel)
                {
                    createInfo.Material.BaseColor[channel] = m_OuterBaseColor[channel];
                }
                createInfo.Material.Roughness = m_OuterRoughness;
            }
        }
        else
        {
            createInfo.Material.TerrainBlend.Splat = m_Splat;
        }
        createInfo.DebugName = logicalPath.c_str();
        auto& megaGeometry = m_RenderResources->MegaGeometry();
        const auto megaMesh = megaGeometry.CreateMegaMesh(createInfo);
        if (!megaMesh.IsValid())
        {
            return skip("MegaMesh を作れません");
        }
        const auto model = megaGeometry.RegisterModel(megaMesh, logicalPath, logicalPath);
        if (!model.IsValid())
        {
            megaGeometry.ReleaseMegaMesh(megaMesh);
            return skip("モデルを登録できません");
        }

        auto* child = world->SpawnEntity<TerrainTileEntity>(owner);
        auto* component = child ? world->CreateComponent<MegaGeometryComponent>(child) : nullptr;
        if (!component)
        {
            // 子を外す通知で EndPlay が蓋の論理パスを破棄することがある。
            skip(bLid ? "地表の穴の蓋の Entity を作れません" : "区画の Entity を作れません");
            if (child)
            {
                world->RemoveEntity(child);
            }
            megaGeometry.ReleaseModel(model);
            return false;
        }
        child->SetPosition(0.0f, 0.0f, 0.0f);
        component->SetMegaMeshHandle(megaMesh);
        component->SetCastShadow(GetCastShadow());
        if (bLid)
        {
            component->SetVisible(!m_TerrainSystem->IsHoleOpen(m_TerrainHandle, holeId));
        }
        auto& placed = m_PlacedTiles[record];
        placed.ChildSerial = child->GetSerial();
        placed.Model = model;
        placed.bPlaced = true;
        return true;
    }

    bool TerrainComponent::PlaceTileAt(uint32_t x, uint32_t z)
    {
        const uint32_t tileId = GetTileIdAt(x, z);
        if (tileId == Rendering::Terrain::kInvalidTerrainTileId)
        {
            return false;
        }
        return PlaceTile({x, z}, tileId);
    }

    void TerrainComponent::RemoveTileAt(uint32_t x, uint32_t z)
    {
        const uint32_t tileId = GetTileIdAt(x, z);
        if (tileId == Rendering::Terrain::kInvalidTerrainTileId || !m_PlacedTiles[tileId].bPlaced)
        {
            return;
        }
        ReleaseTile(tileId, true);

        // 子を外す通知で区画が置き直されたり、EndPlay が配列を空にしたりするので、毎回今の配置を調べる。
        for (size_t i = 0; i < m_Lids.size(); ++i)
        {
            const size_t record = m_Tiles.size() + i;
            const auto& tiles = m_Lids[i].TileIds;
            if (m_PlacedTiles[record].bPlaced && std::none_of(tiles.begin(), tiles.end(), [this](uint32_t id)
                {
                    return m_PlacedTiles[id].bPlaced;
                }))
            {
                ReleaseTile(record, true);
            }
        }
    }

    Entity* TerrainComponent::FindTileChild(uint64_t childSerial)
    {
        Entity* owner = GetOwner();
        if (!owner)
        {
            return nullptr;
        }
        for (auto* inner : owner->GetInners())
        {
            auto* child = dynamic_cast<TerrainTileEntity*>(inner);
            if (child && child->GetSerial() == childSerial)
            {
                return child;
            }
        }
        return nullptr;
    }

    void TerrainComponent::ReleaseTile(size_t record, bool bRemoveChild)
    {
        if (!m_PlacedTiles[record].bPlaced)
        {
            return;
        }

        // 子を外す通知から同じ区画の操作や EndPlay が呼ばれても、元のモデルはここでだけ返す。
        const PlacedTile placed = m_PlacedTiles[record];
        auto* resources = m_RenderResources;
        m_PlacedTiles[record] = {};
        if (record < m_Tiles.size())
        {
            --m_PlacedTileCount;
        }

        if (Entity* child = bRemoveChild ? FindTileChild(placed.ChildSerial) : nullptr)
        {
            if (World* world = child->GetWorld())
            {
                world->RemoveEntity(child);
            }
            else if (Entity* owner = GetOwner(); owner && owner->RemoveInner(child))
            {
                if (child->HasFlag(OF_HeapOwned))
                {
                    child->SetFlag(OF_PendingDestroy, true);
                }
                else
                {
                    child->Finalize();
                    delete child;
                }
            }
        }
        resources->MegaGeometry().ReleaseModel(placed.Model);
    }

    void TerrainComponent::ReleaseAllTiles()
    {
        // 子を外す通知で EndPlay が配列を空にしたり、持ち主や祖先が破棄待ちになったりする。
        for (size_t record = 0; record < m_PlacedTiles.size(); ++record)
        {
            if (!m_PlacedTiles[record].bPlaced)
            {
                continue;
            }
            Entity* owner = GetOwner();
            bool bRemoveChild = owner != nullptr;
            for (Entity* ancestor = owner; ancestor; ancestor = ancestor->GetParentEntity())
            {
                if (ancestor->IsPendingDestroy())
                {
                    bRemoveChild = false;
                    break;
                }
            }
            // 持ち主ごと破棄する子は Inner の連鎖に任せ、モデルだけを EndPlay で返す。
            if (!bRemoveChild && !m_bEndingPlay)
            {
                return;
            }
            ReleaseTile(record, bRemoveChild);
        }
    }

    bool TerrainComponent::IsTilePlacedAt(uint32_t x, uint32_t z) const
    {
        const uint32_t tileId = GetTileIdAt(x, z);
        return tileId != Rendering::Terrain::kInvalidTerrainTileId && m_PlacedTiles[tileId].bPlaced;
    }

    uint32_t TerrainComponent::GetTileIdAt(uint32_t x, uint32_t z) const
    {
        if (!m_TerrainHandle.IsValid() || x >= m_TileCountX || z >= m_TileCountZ)
        {
            return Rendering::Terrain::kInvalidTerrainTileId;
        }
        return z * m_TileCountX + x;
    }

    void TerrainComponent::CollectTilesInBounds(const Streaming::StreamingBounds& bounds,
        Container::VariableArray<Streaming::TerrainTileCoordinate>& out) const
    {
        out.clear();
        if (!m_TerrainHandle.IsValid() || !m_HeightField)
        {
            return;
        }
        const auto layout = m_HeightField->GetGridLayout();
        for (uint32_t z = 0; z < m_TileCountZ; ++z)
        {
            const double firstZ = static_cast<double>(z) * m_TileCells;
            // 外周の端数も最後の区画に含め、実際に覆う升目の範囲の中点を使う。
            const double endZ = z + 1u == m_TileCountZ ? layout.Rows - 1u :
                std::min(firstZ + m_TileCells, static_cast<double>(layout.Rows - 1u));
            const float cz = static_cast<float>(layout.FirstZ + (firstZ + endZ) * 0.5 * layout.Spacing);
            for (uint32_t x = 0; x < m_TileCountX; ++x)
            {
                const double firstX = static_cast<double>(x) * m_TileCells;
                const double endX = x + 1u == m_TileCountX ? layout.Columns - 1u :
                    std::min(firstX + m_TileCells, static_cast<double>(layout.Columns - 1u));
                const float cx = static_cast<float>(layout.FirstX + (firstX + endX) * 0.5 * layout.Spacing);
                if (Streaming::ContainsHorizontalPoint(bounds, cx, cz))
                {
                    out.push_back({x, z});
                }
            }
        }
    }

    Streaming::ETerrainTileSiteState TerrainComponent::TileSite::GetSiteState() const
    {
        if (m_Owner->m_TerrainHandle.IsValid())
        {
            return Streaming::ETerrainTileSiteState::Ready;
        }
        return m_Owner->m_bLoadFailed ? Streaming::ETerrainTileSiteState::Failed :
            Streaming::ETerrainTileSiteState::Loading;
    }

    void TerrainComponent::TileSite::CollectTilesInBounds(const Streaming::StreamingBounds& bounds,
        Container::VariableArray<Streaming::TerrainTileCoordinate>& outTiles) const
    {
        m_Owner->CollectTilesInBounds(bounds, outTiles);
    }

    uint32_t TerrainComponent::TileSite::GetTileId(const Streaming::TerrainTileCoordinate& tile) const
    {
        return m_Owner->GetTileIdAt(tile.X, tile.Z);
    }

    bool TerrainComponent::TileSite::PlaceTile(const Streaming::TerrainTileCoordinate& tile)
    {
        return m_Owner->PlaceTileAt(tile.X, tile.Z);
    }

    void TerrainComponent::TileSite::RemoveTile(const Streaming::TerrainTileCoordinate& tile)
    {
        m_Owner->RemoveTileAt(tile.X, tile.Z);
    }

    bool TerrainComponent::TileSite::IsTilePlaced(const Streaming::TerrainTileCoordinate& tile) const
    {
        return m_Owner->IsTilePlacedAt(tile.X, tile.Z);
    }

    void TerrainComponent::OnEcsRowDetaching()
    {
        ScopedFlag detaching(m_bDetaching);
        // 部品だけを外すときは先に自分の行の親が切れる。部分木ごと外すときは親が残る。
        // 子の行は作成の予約中にも存在しないので、子の行の有無では区別できない。
        Ecs::EcsHierarchy hierarchy{};
        if (Ecs::EcsReadColumnPart(GetEcsRow(), Ecs::EcsColumnInfoOf<Ecs::EcsHierarchy>().Type,
                                   0, sizeof(hierarchy), &hierarchy) && hierarchy.Parent.IsNull())
        {
            ReleaseAllTiles();
        }
        Component::OnEcsRowDetaching();
    }

    void TerrainComponent::OnRemovingFromOwnerOutsideWorld()
    {
        ScopedFlag detaching(m_bDetaching);
        ReleaseAllTiles();
        Component::OnRemovingFromOwnerOutsideWorld();
    }

    void TerrainComponent::EndPlay()
    {
        if (m_bEndingPlay || (!bBegunPlay && !m_RenderResources && !m_TerrainSystem))
        {
            return;
        }
        ScopedFlag ending(m_bEndingPlay);
        DetachProtectionAndTrailBase();
        m_ProtectionMap = nullptr;
        m_TrailField = nullptr;
        SetTickEnabled(false);
        ReleaseAllTiles();
        ReleaseSplatTextures();
        if (m_TerrainSystem && m_TerrainHandle.IsValid())
        {
            if (m_bTileStreaming)
            {
                for (uint32_t z = 0; z < m_TileCountZ; ++z)
                {
                    for (uint32_t x = 0; x < m_TileCountX; ++x)
                    {
                        m_TerrainSystem->SetTileResident(GetTileIdAt(x, z), true);
                    }
                }
            }
            m_TerrainSystem->UnregisterTerrain(m_TerrainHandle);
        }
        ReleaseOuterTerrains();
        m_TerrainHandle = {};
        m_HeightField.reset();
        m_AssetSystem.reset();
        for (float& channel : m_OuterBaseColor)
        {
            channel = 0.0f;
        }
        m_OuterRoughness = 0.0f;
        m_bHasOuterMaterial = false;
        m_PlacedTiles.clear();
        m_Lids.clear();
        m_Tiles.clear();
        m_TileCountX = 0;
        m_TileCountZ = 0;
        m_TileCells = 0;
        m_NextTile = 0;
        m_PlacedTileCount = 0;
        m_bLoadFailed = false;
        m_RenderResources = nullptr;
        m_TerrainSystem = nullptr;
        Component::EndPlay();
    }
} // namespace NorvesLib::Core::Component

#include "Resource/SkinnedMaterialBuilder.h"

#include "Animation/SkeletalAssetResource.h"
#include "Component/SkinnedMeshComponent.h"
#include "Container/UnorderedMap.h"
#include "Logging/LogMacros.h"
#include "Rendering/RenderResources.h"
#include "Rendering/TextureAssetLoader.h"
#include "Rendering/TextureUploadProfile.h"
#include "Resource/ImportedOpaqueRuntime.h"
#include "RHI/ITexture.h"
#include "RHI/RHIErrors.h"
#include "Text/IdentityPool.h"

#include <utility>

namespace NorvesLib::Core::ResourceIO
{
    namespace
    {
        constexpr const char* TextureRole = "main_render";
        constexpr uint32_t TextureRequestId = 0;

        const char* StagingFailureReason(ModelStaging::MaterialStagingStatus status)
        {
            switch (status)
            {
            case ModelStaging::MaterialStagingStatus::InvalidRecord:
                return "imported_opaque: invalid_material_values";
            case ModelStaging::MaterialStagingStatus::InvalidPath:
            case ModelStaging::MaterialStagingStatus::InvalidReference:
                return "imported_opaque: logical_path";
            default:
                return "imported_opaque: layout";
            }
        }

        struct TexturePath
        {
            size_t Role;
            Container::AnsiString LogicalPath;
            Container::String RequestPath;
        };

        struct PendingMaterial
        {
            Rendering::MaterialHandle Handle;
            Rendering::MaterialCreateData Data;
            float EmissiveColor[3]{};
            float EmissiveLuminanceNits = 0.0f;
        };

        struct TextureUse
        {
            size_t MaterialIndex;
            bool bRoles[4]{}; // 基本色・法線・ORM・発光の順。
        };

        struct PendingTexture
        {
            Container::AnsiString LogicalPath;
            Container::String RequestPath;
            Container::VariableArray<TextureUse> Uses;
            Rendering::TextureHandle OwnedVirtualTexture;
        };

        using TextureIndices = Container::UnorderedMap<Identity, size_t, Identity::Hasher>;

        struct MaterialTextureState
        {
            explicit MaterialTextureState(Rendering::RenderResources& resources) : Resources(resources) {}

            Rendering::RenderResources& Resources;
            Container::VariableArray<PendingMaterial> Materials;
            Container::VariableArray<PendingTexture> Textures;

            void AddMaterial(const SkinnedMaterialSlotResult& slot, const ModelStaging::ImportedMaterialStaging& staging,
                             Container::VariableArray<TexturePath>& pending, TextureIndices& textureIndices)
            {
                const size_t materialIndex = Materials.size();
                auto& update = Materials.emplace_back();
                update.Handle = slot.Material;
                update.Data = slot.CreateData;
                for (size_t component = 0; component < 3; ++component)
                {
                    update.EmissiveColor[component] = staging.EmissiveColor[component];
                }
                update.EmissiveLuminanceNits = staging.EmissiveLuminanceNits;

                // 同じ画像を複数の枠で使う材質も、通知ごとに一度だけ更新する。
                for (auto& path : pending)
                {
                    const auto [it, bInserted] = textureIndices.try_emplace(
                        Identity(path.LogicalPath.c_str()), Textures.size());
                    if (bInserted)
                    {
                        auto& texture = Textures.emplace_back();
                        texture.LogicalPath = std::move(path.LogicalPath);
                        texture.RequestPath = std::move(path.RequestPath);
                    }
                    auto& uses = Textures[it->second].Uses;
                    if (uses.empty() || uses.back().MaterialIndex != materialIndex)
                    {
                        uses.push_back({materialIndex});
                    }
                    uses.back().bRoles[path.Role] = true;
                }
            }

            void Apply(size_t index, const Rendering::TextureResources::MaterialTextureResult& result)
            {
                auto& texture = Textures[index];
                if (!result.Handle.IsValid())
                {
                    NORVES_LOG_ERROR("SkinnedMaterial", "材質の画像を読み込めません path=%s",
                                     texture.LogicalPath.c_str());
                    return;
                }
                // 更新の成否にかかわらず、受け取った VT は項目の破棄時に返す。
                if (result.bOwnedVirtualTexture)
                {
                    texture.OwnedVirtualTexture = result.Handle;
                }
                for (const auto& use : texture.Uses)
                {
                    auto& material = Materials[use.MaterialIndex];
                    auto& data = material.Data;
                    if (use.bRoles[0])
                    {
                        data.AlbedoTexture = result.Handle;
                    }
                    if (use.bRoles[1])
                    {
                        data.NormalTexture = result.Handle;
                        const auto normal = Resources.Textures().GetRHITexturePtr(result.Handle);
                        data.bNormalTwoChannel = normal && normal->GetFormat() == RHI::Format::BC5_UNORM;
                    }
                    if (use.bRoles[2])
                    {
                        data.ORMTexture = result.Handle;
                    }
                    if (use.bRoles[3])
                    {
                        data.EmissiveTexture = result.Handle;
                        for (size_t i = 0; i < 3; ++i)
                        {
                            data.EmissiveColor[i] = material.EmissiveColor[i];
                        }
                        data.EmissiveLuminanceNits = material.EmissiveLuminanceNits;
                    }
                    if (!Resources.Materials().Update(material.Handle, data))
                    {
                        NORVES_LOG_ERROR("SkinnedMaterial", "材質の画像を更新できません path=%s",
                                         texture.LogicalPath.c_str());
                    }
                }
            }
        };

        void RequestTextures(const Container::TSharedPtr<MaterialTextureState>& state)
        {
            const Container::TWeakPtr<MaterialTextureState> weak = state;
            for (size_t i = 0; i < state->Textures.size(); ++i)
            {
                try
                {
                    Rendering::TextureResources::MaterialTextureRequest request;
                    request.Path = std::move(state->Textures[i].RequestPath);
                    request.ColorEncoding = Rendering::TextureColorEncoding::Default;
                    request.IsCancelled = [weak]()
                    {
                        return weak.expired();
                    };
                    auto onLoaded = [weak, i](const Rendering::TextureResources::MaterialTextureResult& result)
                    {
                        if (const auto current = weak.lock())
                        {
                            current->Apply(i, result);
                        }
                    };
                    state->Resources.Textures().LoadMaterialTextureAsync(std::move(request), std::move(onLoaded));
                }
                catch (const RHI::DeviceLostError&)
                {
                    throw;
                }
                catch (...)
                {
                    state->Apply(i, {});
                }
            }
        }

        // 検査と世代の再確認を終えてから全常駐の画像を作り、VT の候補はパスだけを残す。
        bool FinalizeTextures(const ModelStaging::ImportedMaterialStaging& source,
                              Rendering::TextureResources& textures,
                              bool bUseVirtualTexture,
                              Rendering::MaterialCreateData& data,
                              Container::VariableArray<TexturePath>& pending,
                              Container::VariableArray<Container::TSharedPtr<const void>>& owners,
                              Container::AnsiString& reason)
        {
            Rendering::PreparedTextureAsset prepared[4];
            const Container::AnsiString* paths[] = {&source.AlbedoPath, &source.NormalPath, &source.ArmPath,
                                                    &source.EmissivePath};
            const char* roles[] = {"albedo", "normal", "arm", "emissive"};
            for (size_t i = 0; i < 4; ++i)
            {
                if (paths[i]->empty() || (i == 2 && source.ArmMask == 0) ||
                    (i == 3 && !(source.EmissiveLuminanceNits > 0.0f)))
                {
                    continue;
                }
                const Container::String path(Container::StringView(paths[i]->data(), paths[i]->size()));
                prepared[i] = textures.PrepareTextureAssetForWorker(path, {}, TextureRole, TextureRequestId);
                if (prepared[i].Status != Rendering::PreparedTextureAssetStatus::CookedReady || !prepared[i].Payload ||
                    !textures.IsPreparedTextureAssetCurrent(prepared[i]))
                {
                    reason = "imported_opaque: cooked_texture_required role=";
                    reason += roles[i];
                    return false;
                }
                const auto textureRole = static_cast<ModelStaging::ImportedTextureRole>(i);
                const bool bRequireOpaqueAlpha = textureRole == ModelStaging::ImportedTextureRole::Albedo &&
                                                 source.Alpha == ModelStaging::ImportedAlphaMode::Opaque;
                if (!ModelStaging::ValidateImportedTexture(prepared[i].Payload->Texture, textureRole,
                                                           bRequireOpaqueAlpha, reason))
                {
                    reason += " role=";
                    reason += roles[i];
                    return false;
                }
            }

            ModelStaging::ImportedArmChannels arm;
            bool bCompressedArm = false;
            if (source.ArmMask != 0)
            {
                if (!prepared[2].Payload)
                {
                    reason = "imported_opaque: cooked_texture_required role=arm";
                    return false;
                }
                const auto& texture = prepared[2].Payload->Texture;
                bCompressedArm = Asset::IsCookedTextureBlockCompressed(texture.PixelFormat);
                if (!bCompressedArm && !ModelStaging::SplitImportedArmChannels(texture, source.ArmMask, arm, reason))
                {
                    return false;
                }
            }

            // 全 texture の世代を作成直前に再確認する。
            for (const auto& texture : prepared)
            {
                if (texture.Payload && !textures.IsPreparedTextureAssetCurrent(texture))
                {
                    reason = "imported_opaque: texture_generation_changed";
                    return false;
                }
            }

            Rendering::ScopedTextureCreateUploadProfileRole profileRole(TextureRole);
            Rendering::TextureHandle* standard[] = {&data.AlbedoTexture, &data.NormalTexture,
                                                    &data.ORMTexture, &data.EmissiveTexture};
            for (size_t i = 0; i < 4; ++i)
            {
                if (!prepared[i].Payload || (i == 2 && !bCompressedArm))
                {
                    continue;
                }
                const auto& texture = prepared[i].Payload->Texture;
                if (bUseVirtualTexture && texture.bTiled && Asset::IsCookedTextureBlockCompressed(texture.PixelFormat))
                {
                    pending.push_back({i, std::move(prepared[i].LogicalPath), std::move(prepared[i].RequestPath)});
                    if (i == 3)
                    {
                        // 画像が届く前に材質全体が一様に光るのを防ぐ。
                        for (float& component : data.EmissiveColor)
                        {
                            component = 0.0f;
                        }
                        data.EmissiveLuminanceNits = 0.0f;
                    }
                    continue;
                }
                *standard[i] = textures.FinalizePreparedTextureAsset(prepared[i], TextureRole, TextureRequestId);
                if (!standard[i]->IsValid())
                {
                    reason = "imported_opaque: texture_finalize role=";
                    reason += roles[i];
                    return false;
                }
            }

            if (data.NormalTexture.IsValid())
            {
                const auto normal = textures.GetRHITexturePtr(data.NormalTexture);
                data.bNormalTwoChannel = normal && normal->GetFormat() == RHI::Format::BC5_UNORM;
            }

            // 圧縮した ORM は、マスクにない成分の定数も焼き込んであるので 1 枚で使う。
            if (bCompressedArm)
            {
                return true;
            }

            Rendering::TextureHandle* channels[] = {&data.AOTexture, &data.RoughnessTexture, &data.MetallicTexture};
            const char* suffixes[] = {"_AO", "_Roughness", "_Metallic"};
            for (size_t i = 0; i < 3; ++i)
            {
                if ((source.ArmMask & (1u << i)) == 0)
                {
                    continue;
                }
                Rendering::TextureCreateInfo info;
                info.Width = arm.Mips[0].Width;
                info.Height = arm.Mips[0].Height;
                info.MipLevels = static_cast<uint32_t>(arm.Mips.size());
                info.PixelFormat = Rendering::TextureCreateInfo::Format::R8_UNORM;
                info.DebugName = data.DebugName + suffixes[i];
                const auto handle = textures.CreateTexture(info);
                if (!handle.IsValid())
                {
                    reason = "imported_opaque: arm_channel_finalize";
                    return false;
                }
                // Adopt が例外を送出した場合は、その中で handle が解放される。
                auto owner = textures.AdoptAnonymousTexture(handle);
                if (!owner)
                {
                    textures.ReleaseTexture(handle);
                    reason = "imported_opaque: arm_channel_owner";
                    return false;
                }
                owners.push_back(std::move(owner));
                *channels[i] = handle;
                const auto texture = textures.GetRHITexturePtr(handle);
                if (!texture)
                {
                    reason = "imported_opaque: arm_channel_pointer";
                    return false;
                }
                // cook 済みの全 mip をそれぞれ送る。
                for (size_t level = 0; level < arm.Mips.size(); ++level)
                {
                    const auto& mip = arm.Mips[level];
                    texture->Update(mip.Pixels[i].data(), mip.Width, static_cast<uint32_t>(mip.Pixels[i].size()),
                                    static_cast<uint32_t>(level), 0);
                }
            }
            // 発光画像は正の nits とパスがある場合に読み込み、0 nits では読み込まない。
            return true;
        }
    } // namespace

    struct SkinnedMaterialBuilder::Entry
    {
        explicit Entry(Rendering::RenderResources& resources) : Resources(resources) {}

        ~Entry()
        {
            // 材質を全て解放してから、所有する VT と R8 を順に返す。
            for (const auto handle : Materials)
            {
                Resources.Materials().Release(handle);
            }
            if (State)
            {
                for (const auto& texture : State->Textures)
                {
                    if (texture.OwnedVirtualTexture.IsValid())
                    {
                        Resources.Textures().ReleaseTexture(texture.OwnedVirtualTexture);
                    }
                }
            }
            TextureOwners.clear();
            State.reset();
        }

        Rendering::RenderResources& Resources;
        Container::TWeakPtr<SkinnedMeshResource> Mesh;
        uint64_t Generation = 0;
        Container::TSharedPtr<const SkinnedMaterialBuildResult> Result;
        Container::VariableArray<Rendering::MaterialHandle> Materials;
        Container::TSharedPtr<MaterialTextureState> State;
        Container::VariableArray<Container::TSharedPtr<const void>> TextureOwners;
    };

    SkinnedMaterialBuilder::SkinnedMaterialBuilder(Rendering::RenderResources& resources,
                                                   Thread::Thread::ThreadId owner)
        : m_Resources(resources), m_Owner(owner)
    {
    }

    SkinnedMaterialBuilder::~SkinnedMaterialBuilder()
    {
        Clear();
    }

    bool SkinnedMaterialBuilder::IsOwnerThread() const
    {
        return m_Owner != Thread::Thread::ThreadId{} && m_Owner == Thread::Thread::GetCurrentThreadId();
    }

    Container::TSharedPtr<const SkinnedMaterialBuildResult> SkinnedMaterialBuilder::Build(
        const Container::TSharedPtr<SkeletalAssetResource>& asset)
    {
        auto result = Container::MakeShared<SkinnedMaterialBuildResult>();
        if (!IsOwnerThread())
        {
            result->Status = SkinnedMaterialBuildStatus::WrongThread;
            return result;
        }
        if (!asset || !asset->GetMesh())
        {
            result->Status = SkinnedMaterialBuildStatus::InvalidAsset;
            return result;
        }
        const auto mesh = asset->GetMesh();
        if (!mesh->IsSplitV1())
        {
            result->Status = SkinnedMaterialBuildStatus::NotSplitMesh;
            return result;
        }
        if (!mesh->IsLoaded())
        {
            result->Status = SkinnedMaterialBuildStatus::NotLoaded;
            return result;
        }

        Collect();
        const uint64_t generation = mesh->GetSplitMeshGeneration();
        for (const auto& entry : m_Entries)
        {
            if (entry->Generation == generation && entry->Mesh.lock() == mesh)
            {
                return entry->Result;
            }
        }

        const auto& sources = mesh->GetSlotMaterialSources();
        result->MeshResourceId = mesh->GetResourceId();
        result->Generation = generation;
        result->Status = SkinnedMaterialBuildStatus::Success;
        result->Slots.reserve(sources.size());
        m_Entries.reserve(m_Entries.size() + 1);
        auto entry = Container::MakeUnique<Entry>(m_Resources);
        entry->Mesh = mesh;
        entry->Generation = generation;
        entry->Materials.reserve(sources.size());
        const bool bUseVirtualTexture = m_Resources.Textures().IsMaterialVirtualTextureEnabled();
        TextureIndices textureIndices;

        for (size_t i = 0; i < sources.size(); ++i)
        {
            const auto& source = sources[i];
            result->Slots.emplace_back();
            auto& slot = result->Slots.back();
            slot.Slot = static_cast<uint32_t>(i);
            slot.Name = source.SlotName;

            const auto buildSlot = [&]()
            {
                ModelStaging::ImportedMaterialStaging staging;
                const auto status = ModelStaging::BuildImportedMaterialStaging(
                    source.Record, Container::Span<const Container::AnsiString>(source.Textures, 4), staging);
                if (status != ModelStaging::MaterialStagingStatus::Success)
                {
                    slot.Status = SkinnedMaterialSlotStatus::InvalidMaterial;
                    slot.Reason = StagingFailureReason(status);
                    return;
                }
                if (!ModelStaging::ValidateImportedOpaqueMaterial(staging, slot.Reason))
                {
                    slot.Status = SkinnedMaterialSlotStatus::Unsupported;
                    return;
                }
                if (staging.Alpha == ModelStaging::ImportedAlphaMode::Mask)
                {
                    slot.Status = SkinnedMaterialSlotStatus::Unsupported;
                    slot.Reason = "imported_opaque: alphaMode_mask_unsupported";
                    return;
                }
                if (staging.bDoubleSided)
                {
                    slot.Status = SkinnedMaterialSlotStatus::Unsupported;
                    slot.Reason = "imported_opaque: doubleSided_unsupported";
                    return;
                }
                if ((staging.ArmMask & 1u) != 0 && staging.OcclusionStrength != 1.0f)
                {
                    slot.Status = SkinnedMaterialSlotStatus::Unsupported;
                    slot.Reason = "imported_opaque: occlusionStrength_requires_shader_support";
                    return;
                }

                Rendering::MaterialCreateData data;
                for (size_t component = 0; component < 4; ++component)
                {
                    data.BaseColor[component] = staging.BaseColor[component];
                }
                for (size_t component = 0; component < 3; ++component)
                {
                    data.EmissiveColor[component] = staging.EmissiveColor[component];
                }
                data.EmissiveLuminanceNits = staging.EmissiveLuminanceNits;
                data.Metallic = staging.Metallic;
                data.Roughness = staging.Roughness;
                data.NormalScale = staging.NormalScale;
                data.Blend = Rendering::BlendMode::Opaque;
                data.bTwoSided = false;
                data.Shading = Rendering::ShadingModel::DefaultLit;
                data.DebugName = "Skinned:";
                data.DebugName += slot.Name;

                Container::VariableArray<Container::TSharedPtr<const void>> owners;
                Container::VariableArray<TexturePath> pending;
                const size_t firstOwner = entry->TextureOwners.size();
                try
                {
                    if (!FinalizeTextures(staging, m_Resources.Textures(), bUseVirtualTexture, data, pending,
                                          owners, slot.Reason))
                    {
                        slot.Status = SkinnedMaterialSlotStatus::TextureFailed;
                        return;
                    }
                    for (auto& owner : owners)
                    {
                        entry->TextureOwners.push_back(std::move(owner));
                    }
                }
                catch (...)
                {
                    entry->TextureOwners.resize(firstOwner);
                    slot.Status = SkinnedMaterialSlotStatus::TextureFailed;
                    slot.Reason = "imported_opaque: texture_exception";
                    return;
                }

                slot.CreateData = std::move(data);

                Rendering::MaterialHandle material;
                try
                {
                    material = m_Resources.Materials().Create(slot.CreateData);
                }
                catch (...)
                {
                    entry->TextureOwners.resize(firstOwner);
                    slot.Status = SkinnedMaterialSlotStatus::CreateFailed;
                    slot.Reason = "imported_opaque: material_create";
                    return;
                }
                if (!material.IsValid())
                {
                    entry->TextureOwners.resize(firstOwner);
                    slot.Status = SkinnedMaterialSlotStatus::CreateFailed;
                    slot.Reason = "imported_opaque: material_create";
                    return;
                }
                try
                {
                    entry->Materials.push_back(material);
                }
                catch (...)
                {
                    m_Resources.Materials().Release(material);
                    throw;
                }
                slot.Material = material;
                slot.Status = SkinnedMaterialSlotStatus::Created;
                slot.Reason.clear();

                if (!pending.empty())
                {
                    if (!entry->State)
                    {
                        entry->State = Container::MakeShared<MaterialTextureState>(m_Resources);
                    }
                    entry->State->AddMaterial(slot, staging, pending, textureIndices);
                }
            };
            buildSlot();
            if (slot.Status != SkinnedMaterialSlotStatus::Created)
            {
                result->Status = SkinnedMaterialBuildStatus::PartialFailure;
                NORVES_LOG_WARNING("SkinnedMaterial", "slot=%u の材質を作成できません: %s", slot.Slot,
                                   slot.Reason.c_str());
            }
        }

        // キャッシュからは要求中に通知されるので、先に全ての使い先を確定する。
        if (entry->State)
        {
            RequestTextures(entry->State);
        }
        entry->Result = result;
        m_Entries.push_back(std::move(entry));
        return result;
    }

    SkinnedMaterialBindResult SkinnedMaterialBuilder::Bind(Component::SkinnedMeshComponent& component,
                                                           const SkinnedMaterialBuildResult& result) const
    {
        SkinnedMaterialBindResult bound;
        if (!IsOwnerThread())
        {
            return bound;
        }
        const auto& asset = component.GetSkeletalAsset();
        if (!asset || !asset->GetMesh())
        {
            return bound;
        }
        const auto& mesh = asset->GetMesh();
        if (mesh->GetResourceId() != result.MeshResourceId || mesh->GetSplitMeshGeneration() != result.Generation)
        {
            return bound;
        }
        bound.Slots.reserve(result.Slots.size());
        bound.bAccepted = true;
        for (const auto& slot : result.Slots)
        {
            if (slot.Status != SkinnedMaterialSlotStatus::Created)
            {
                bound.Slots.push_back(SkinnedMaterialBindStatus::NotCreated);
            }
            else if (component.SetSlotMaterial(slot.Slot, slot.Material))
            {
                ++bound.BoundCount;
                bound.Slots.push_back(SkinnedMaterialBindStatus::Bound);
            }
            else
            {
                bound.Slots.push_back(SkinnedMaterialBindStatus::Rejected);
            }
        }
        return bound;
    }

    size_t SkinnedMaterialBuilder::Collect()
    {
        if (!IsOwnerThread())
        {
            return 0;
        }
        size_t removed = 0;
        for (auto it = m_Entries.begin(); it != m_Entries.end();)
        {
            const auto mesh = (*it)->Mesh.lock();
            if (!mesh || !mesh->IsLoaded() || mesh->GetSplitMeshGeneration() != (*it)->Generation)
            {
                it = m_Entries.erase(it);
                ++removed;
            }
            else
            {
                ++it;
            }
        }
        return removed;
    }

    void SkinnedMaterialBuilder::Clear()
    {
        if (IsOwnerThread())
        {
            m_Entries.clear();
        }
    }

    size_t SkinnedMaterialBuilder::GetEntryCount() const noexcept
    {
        return m_Entries.size();
    }
} // namespace NorvesLib::Core::ResourceIO

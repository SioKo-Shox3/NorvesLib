// 確認ビューアで骨格付き glTF の材質スロットごとに係数と画像番号を読み取る。
#include "GameModes/AssetPreview/AssetPreviewSkinMaterialPlan.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/FixedArray.h"
#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/Resource/SkeletalLimits.h"

#include <algorithm>
#include <utility>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    using Core::Container::FixedArray;
    using Core::Container::String;
    using Core::Container::StringBuilder;
    using Core::Container::VariableArray;
    using Core::JsonValue;
    using Core::Skeletal::MaximumMaterialSlotCount;

    namespace
    {
        /// 小数の切り捨てで別の要素を指さないよう、元の数値と照合する。
        uint32_t ReadIndex(JsonValue value)
        {
            const uint32_t index = value.AsUInt32(UINT32_MAX);
            return value.AsNumber(-1.0) == index ? index : UINT32_MAX;
        }

        void ReadMaterial(JsonValue root, JsonValue material, AssetPreviewSkinSlot& slot)
        {
            const auto pbr = material.FindMember("pbrMetallicRoughness");
            const auto color = pbr.FindMember("baseColorFactor");
            for (size_t i = 0; i < 4; ++i)
            {
                slot.BaseColorFactor[i] = static_cast<float>(color.GetArrayElement(i).AsNumber(1.0));
            }
            slot.MetallicFactor = static_cast<float>(pbr.FindMember("metallicFactor").AsNumber(1.0));
            slot.RoughnessFactor = static_cast<float>(pbr.FindMember("roughnessFactor").AsNumber(1.0));

            const auto textures = root.FindMember("textures");
            const auto imageCount = root.FindMember("images").GetArraySize();
            const auto findImageIndex = [&](JsonValue info)
            {
                const auto texture = textures.GetArrayElement(ReadIndex(info.FindMember("index")));
                const auto image = ReadIndex(texture.FindMember("source"));
                return image < imageCount ? image : UINT32_MAX;
            };
            slot.Albedo.ImageIndex = findImageIndex(pbr.FindMember("baseColorTexture"));
            slot.Normal.ImageIndex = findImageIndex(material.FindMember("normalTexture"));
            slot.Arm.ImageIndex = findImageIndex(pbr.FindMember("metallicRoughnessTexture"));
        }

        /// スロットの並びを保ったまま、材質番号順に同名を解消する。元の名前もすべて予約する。
        bool ResolveSlotNames(VariableArray<AssetPreviewSkinSlot>& slots, const VariableArray<String>& bases)
        {
            FixedArray<size_t, MaximumMaterialSlotCount> order{};
            for (size_t i = 0; i < slots.size(); ++i)
            {
                order[i] = i;
            }
            std::sort(order.begin(), order.begin() + slots.size(), [&](size_t a, size_t b)
            {
                return slots[a].MaterialIndex < slots[b].MaterialIndex;
            });

            for (size_t i = 0; i < slots.size(); ++i)
            {
                auto& slot = slots[order[i]];
                const auto& base = bases[order[i]];
                if (std::count(bases.begin(), bases.end(), base) == 1)
                {
                    slot.Name = base;
                    continue;
                }

                const String stem = slot.MaterialIndex == UINT32_MAX
                    ? base + " [default]"
                    : StringBuilder(base).AppendFormat(" [%u]", slot.MaterialIndex).ToString();
                for (uint32_t suffix = 0; suffix <= MaximumMaterialSlotCount * 2; ++suffix)
                {
                    String candidate = suffix == 0 ? stem : StringBuilder(stem).AppendFormat("_%u", suffix).ToString();
                    if (std::find(bases.begin(), bases.end(), candidate) == bases.end() &&
                        std::none_of(slots.begin(), slots.end(), [&](const auto& other) { return other.Name == candidate; }))
                    {
                        slot.Name = std::move(candidate);
                        break;
                    }
                }
                if (slot.Name.empty())
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool BuildAssetPreviewSkinMaterialPlan(JsonValue root, VariableArray<AssetPreviewSkinSlot>& outSlots,
                                           String& outReason)
    {
        outSlots.clear();
        outReason.clear();
        const auto meshes = root.FindMember("meshes");
        if (!meshes.IsArray())
        {
            outReason = "meshes_missing";
            return false;
        }
        if (meshes.GetArraySize() == 0)
        {
            return true;
        }
        if (meshes.GetArraySize() != 1)
        {
            outReason = "unsupported_mesh_count";
            return false;
        }
        const auto primitives = meshes.GetArrayElement(0).FindMember("primitives");
        if (!primitives.IsArray())
        {
            outReason = "primitives_missing";
            return false;
        }
        if (primitives.GetArraySize() == 0)
        {
            return true;
        }
        if (primitives.GetArraySize() > Core::Skeletal::MaximumSubmeshCount)
        {
            outReason = "submesh_limit_exceeded";
            return false;
        }

        const auto materials = root.FindMember("materials");
        if (materials.IsValid() && !materials.IsArray())
        {
            outReason = "materials_invalid";
            return false;
        }
        VariableArray<AssetPreviewSkinSlot> slots;
        VariableArray<String> bases;
        slots.reserve(primitives.GetArraySize());
        bases.reserve(primitives.GetArraySize());
        for (size_t i = 0; i < primitives.GetArraySize(); ++i)
        {
            const auto primitive = primitives.GetArrayElement(i);
            if (!primitive.IsObject())
            {
                outReason = "primitive_invalid";
                return false;
            }
            uint32_t index = UINT32_MAX;
            const auto materialIndex = primitive.FindMember("material");
            if (materialIndex.IsValid())
            {
                index = ReadIndex(materialIndex);
                if (index == UINT32_MAX || index >= materials.GetArraySize())
                {
                    outReason = "material_index_invalid";
                    return false;
                }
            }
            if (std::any_of(slots.begin(), slots.end(), [&](const auto& slot) { return slot.MaterialIndex == index; }))
            {
                continue;
            }
            if (slots.size() >= MaximumMaterialSlotCount)
            {
                outReason = "material_slot_limit_exceeded";
                return false;
            }

            auto& slot = slots.emplace_back();
            slot.MaterialIndex = index;
            if (index == UINT32_MAX)
            {
                bases.emplace_back("Default");
                continue;
            }
            const auto material = materials.GetArrayElement(index);
            const auto name = material.FindMember("name");
            if (!material.IsObject() || (name.IsValid() && !name.IsString()) || name.AsString().find('\0') != String::npos)
            {
                outReason = "material_invalid";
                return false;
            }
            bases.push_back(name.AsString().empty() ? StringBuilder().AppendFormat("Material_%u", index).ToString()
                                                    : name.AsString());
            ReadMaterial(root, material, slot);
        }
        if (!ResolveSlotNames(slots, bases))
        {
            outReason = "material_name_conflict";
            return false;
        }
        outSlots = std::move(slots);
        return true;
    }
} // namespace Game::GameModes

#endif

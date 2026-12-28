#include "Asset/AssetManifest.h"

#include "Asset/AssetPath.h"
#include "Container/VariableArray.h"
#include "Text/JsonDocument.h"
#include "Resource/SkeletalLimits.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdio>
#include <new>
#include <string>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        std::string ToStdString(Container::AnsiStringView view)
        {
            if (view.data() == nullptr || view.size() == 0)
            {
                return {};
            }

            return std::string(view.data(), view.size());
        }

        Container::AnsiString ToAnsiString(Container::AnsiStringView view)
        {
            return Container::AnsiString(ToStdString(view));
        }

        bool IsAsciiPrintable(char value)
        {
            const unsigned char byte = static_cast<unsigned char>(value);
            return byte >= 0x20 && byte <= 0x7e;
        }

        bool IsLowerHex(char value)
        {
            return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
        }

        uint8_t HexValue(char value)
        {
            if (value >= '0' && value <= '9')
            {
                return static_cast<uint8_t>(value - '0');
            }

            return static_cast<uint8_t>(10 + value - 'a');
        }

        bool IsAsciiJsonString(const Container::String &value)
        {
            for (const auto character : value)
            {
                const uint32_t codepoint = static_cast<uint32_t>(character);
                if (codepoint < 0x20 || codepoint == 0x7f || codepoint > 0x7f)
                {
                    return false;
                }
            }

            return true;
        }

        Container::AnsiString JsonStringToAnsi(const Container::String &value)
        {
            std::string result;
            result.reserve(value.size());
            for (const auto character : value)
            {
                result.push_back(static_cast<char>(character));
            }

            return Container::AnsiString(result);
        }

        bool TryReadStringMember(const JsonValue &object, const char *fieldName, Container::AnsiString &outValue)
        {
            const JsonValue field = object.FindMember(fieldName);
            if (!field.IsString())
            {
                return false;
            }

            const Container::String &jsonString = field.AsString();
            if (!IsAsciiJsonString(jsonString))
            {
                return false;
            }

            outValue = JsonStringToAnsi(jsonString);
            return true;
        }

        bool TryReadUInt32Member(const JsonValue &object, const char *fieldName, uint32_t &outValue)
        {
            const JsonValue field = object.FindMember(fieldName);
            if (!field.IsNumber())
            {
                return false;
            }

            const double number = field.AsNumber(-1.0);
            if (number < 0.0 || number > static_cast<double>(UINT32_MAX))
            {
                return false;
            }

            const uint32_t asUInt = field.AsUInt32(UINT32_MAX);
            if (static_cast<double>(asUInt) != number)
            {
                return false;
            }

            outValue = asUInt;
            return true;
        }

        bool ReadRigSplitMetadata(const JsonValue& metadata, AssetCookedReference& reference, uint32_t role)
        {
            const AssetKind kinds[] = {AssetKind::Unknown, AssetKind::Skeleton, AssetKind::Model, AssetKind::Animation};
            const AssetPackageFourCC types[] = {0, MakeAssetPackageFourCC('S', 'k', 'e', '1'),
                                                MakeAssetPackageFourCC('S', 'k', 'm', '1'),
                                                MakeAssetPackageFourCC('A', 'n', 'm', '1')};
            if (!metadata.IsObject() || reference.Kind != kinds[role] || reference.EntryType != types[role] ||
                reference.CookedVersion != 1)
            {
                return false;
            }
            auto& m = reference.RigSplitMetadata;
            Container::AnsiString skeletonId;
            if (!TryReadStringMember(metadata, "skeleton_id", skeletonId) ||
                !TryParseAssetHashHex(skeletonId, m.SkeletonId) ||
                !TryReadUInt32Member(metadata, "profile", m.Profile) ||
                (m.Profile != 1 && m.Profile != 2 && m.Profile != 3) ||
                !TryReadUInt32Member(metadata, "joint_count", m.JointCount) || !m.JointCount ||
                m.JointCount > (m.Profile == 3 ? 256u : 128u))
            {
                return false;
            }
            if (role == 2)
            {
                if (!TryReadUInt32Member(metadata, "vertex_count", m.VertexCount) || !m.VertexCount ||
                    m.VertexCount > 1048576 || !TryReadUInt32Member(metadata, "index_count", m.IndexCount) ||
                    !m.IndexCount || m.IndexCount > 3145728 ||
                    !TryReadUInt32Member(metadata, "submesh_count", m.SubmeshCount) ||
                    !TryReadUInt32Member(metadata, "material_slot_count", m.MaterialSlotCount) ||
                    !TryReadUInt32Member(metadata, "material_count", m.MaterialCount) || !m.MaterialCount ||
                    m.MaterialCount > 8 ||
                    !Skeletal::IsValidSkeletalTableMetadata(m.SubmeshCount, m.MaterialSlotCount, m.IndexCount))
                {
                    return false;
                }
            }
            if (role == 3)
            {
                if (!TryReadUInt32Member(metadata, "clip_count", m.ClipCount) || !m.ClipCount || m.ClipCount > 256 ||
                    !TryReadUInt32Member(metadata, "snapshot_count", m.SnapshotCount) || !m.SnapshotCount ||
                    m.SnapshotCount > m.ClipCount || !TryReadUInt32Member(metadata, "channel_count", m.ChannelCount) ||
                    m.ChannelCount > 32768 || !TryReadUInt32Member(metadata, "sample_count", m.SampleCount) ||
                    m.SampleCount > 1048576)
                {
                    return false;
                }
            }
            // 他roleの数量を紛れ込ませず、誤字も未解決設定として止める。
            for (size_t i = 0; i < metadata.GetObjectSize(); ++i)
            {
                const auto name = JsonStringToAnsi(metadata.GetMemberName(i));
                bool allowed = name == "skeleton_id" || name == "profile" || name == "joint_count";
                if (role == 2)
                {
                    allowed = allowed || name == "vertex_count" || name == "index_count" || name == "submesh_count" ||
                              name == "material_slot_count" || name == "material_count";
                }
                if (role == 3)
                {
                    allowed = allowed || name == "clip_count" || name == "snapshot_count" || name == "channel_count" ||
                              name == "sample_count";
                }
                if (!allowed)
                {
                    return false;
                }
            }
            m.Role = role;
            reference.bHasRigSplitMetadata = true;
            return true;
        }

        bool IsValidLogicalManifestPath(Container::AnsiStringView input, Container::AnsiString &outNormalized)
        {
            const AssetPath path = AssetPath::Normalize(input);
            if (!path.IsValid() || path.IsAbsolute() || !path.HasLogicalPath())
            {
                return false;
            }

            outNormalized = path.GetLogicalPath();
            return !outNormalized.empty();
        }

        uint64_t HashReferenceKey(Container::AnsiStringView logicalPath, AssetKind kind, Container::AnsiStringView variant)
        {
            uint64_t hash = AssetPackageFormatV1::Fnv1a64OffsetBasis;
            const auto mix = [&hash](uint8_t byte)
            {
                hash ^= byte;
                hash *= AssetPackageFormatV1::Fnv1a64Prime;
            };

            for (char byte : logicalPath)
            {
                mix(static_cast<uint8_t>(byte));
            }
            mix(0);
            mix(static_cast<uint8_t>(kind));
            mix(0);
            for (char byte : variant)
            {
                mix(static_cast<uint8_t>(byte));
            }
            return hash;
        }

        AssetManifestResolveResult MakeResolveResult(AssetManifestResolveStatus status)
        {
            AssetManifestResolveResult result;
            result.Status = status;
            return result;
        }
    }

    bool TryParseAssetKind(Container::AnsiStringView text, AssetKind &outKind)
    {
        if (text == Container::AnsiStringView("texture"))
        {
            outKind = AssetKind::Texture;
            return true;
        }

        if (text == Container::AnsiStringView("model"))
        {
            outKind = AssetKind::Model;
            return true;
        }

        if (text == Container::AnsiStringView("audio"))
        {
            outKind = AssetKind::Audio;
            return true;
        }

        if (text == Container::AnsiStringView("raw"))
        {
            outKind = AssetKind::Raw;
            return true;
        }

        if (text == Container::AnsiStringView("video"))
        {
            outKind = AssetKind::Video;
            return true;
        }

        if (text == Container::AnsiStringView("skeleton"))
        {
            outKind = AssetKind::Skeleton;
            return true;
        }
        if (text == Container::AnsiStringView("animation"))
        {
            outKind = AssetKind::Animation;
            return true;
        }
        if (text == Container::AnsiStringView("world"))
        {
            outKind = AssetKind::World;
            return true;
        }
        if (text == Container::AnsiStringView("material"))
        {
            outKind = AssetKind::Material;
            return true;
        }
        if (text == Container::AnsiStringView("collision"))
        {
            outKind = AssetKind::Collision;
            return true;
        }
        outKind = AssetKind::Unknown;
        return false;
    }

    Container::AnsiString GetAssetKindName(AssetKind kind)
    {
        switch (kind)
        {
        case AssetKind::Skeleton:
            return Container::AnsiString("skeleton");
        case AssetKind::Animation:
            return Container::AnsiString("animation");
        case AssetKind::World:
            return Container::AnsiString("world");
        case AssetKind::Material:
            return Container::AnsiString("material");
        case AssetKind::Collision:
            return Container::AnsiString("collision");
        case AssetKind::Texture:
            return Container::AnsiString("texture");
        case AssetKind::Model:
            return Container::AnsiString("model");
        case AssetKind::Audio:
            return Container::AnsiString("audio");
        case AssetKind::Raw:
            return Container::AnsiString("raw");
        case AssetKind::Video:
            return Container::AnsiString("video");
        default:
            return Container::AnsiString("unknown");
        }
    }

    bool TryParseAssetHashHex(Container::AnsiStringView text, uint64_t &outHash)
    {
        if (text.size() != 16)
        {
            return false;
        }

        uint64_t value = 0;
        for (size_t index = 0; index < text.size(); ++index)
        {
            const char character = text[index];
            if (!IsLowerHex(character))
            {
                return false;
            }

            value = (value << 4) | static_cast<uint64_t>(HexValue(character));
        }

        outHash = value;
        return true;
    }

    Container::AnsiString FormatAssetHashHex(uint64_t hash)
    {
        char buffer[17] = {};
        std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
        return Container::AnsiString(buffer);
    }

    bool TryParseAssetPackageFourCCText(Container::AnsiStringView text, AssetPackageFourCC &outFourCC)
    {
        if (text.size() != 4)
        {
            return false;
        }

        for (size_t index = 0; index < text.size(); ++index)
        {
            if (!IsAsciiPrintable(text[index]))
            {
                return false;
            }
        }

        outFourCC = MakeAssetPackageFourCC(text[0], text[1], text[2], text[3]);
        return true;
    }

    Container::AnsiString FormatAssetPackageFourCCText(AssetPackageFourCC fourCC)
    {
        char text[5] = {};
        text[0] = static_cast<char>(fourCC & 0xffu);
        text[1] = static_cast<char>((fourCC >> 8) & 0xffu);
        text[2] = static_cast<char>((fourCC >> 16) & 0xffu);
        text[3] = static_cast<char>((fourCC >> 24) & 0xffu);
        return Container::AnsiString(text);
    }

    struct AssetManifest::ReferenceTable
    {
        Container::VariableArray<AssetCookedReference> References;
        Container::VariableArray<uint64_t> Hashes;
        // 0 は空き枠。使用中の枠には JSON 順の参照番号に 1 を足して格納する。
        Container::VariableArray<uint32_t> Slots;

        // キーが一致する枠か、探索中に最初に見つかった空き枠を返す。
        size_t FindSlot(uint64_t hash, Container::AnsiStringView logicalPath, AssetKind kind,
                        Container::AnsiStringView variant) const
        {
            const size_t mask = Slots.size() - 1;
            size_t slot = hash & mask;
            while (Slots[slot] != 0)
            {
                const size_t index = Slots[slot] - 1;
                if (Hashes[index] == hash)
                {
                    const auto& reference = References[index];
                    if (Container::AnsiStringView(reference.LogicalPath) == logicalPath &&
                        reference.Kind == kind && Container::AnsiStringView(reference.Variant) == variant)
                    {
                        break;
                    }
                }
                slot = (slot + 1) & mask;
            }
            return slot;
        }

        void Reserve(size_t count)
        {
            if (count <= Slots.size() / 2)
            {
                return;
            }
            // 参照番号と、件数の 2 倍以上の枠数が表現できる範囲に限る。
            if (count > UINT32_MAX || count > Slots.max_size() / 2)
            {
                throw std::bad_alloc();
            }

            References.reserve(count);
            Hashes.reserve(count);
            Slots.assign(std::bit_ceil(count * 2), 0);
            for (size_t index = 0; index < References.size(); ++index)
            {
                const auto& reference = References[index];
                const size_t slot = FindSlot(Hashes[index], reference.LogicalPath, reference.Kind, reference.Variant);
                Slots[slot] = static_cast<uint32_t>(index + 1);
            }
        }

        bool AddReference(AssetCookedReference&& reference)
        {
            Reserve(References.size() + 1);
            const uint64_t hash = HashReferenceKey(reference.LogicalPath, reference.Kind, reference.Variant);
            const size_t slot = FindSlot(hash, reference.LogicalPath, reference.Kind, reference.Variant);
            if (Slots[slot] != 0)
            {
                return false;
            }

            References.push_back(std::move(reference));
            Hashes.push_back(hash);
            Slots[slot] = static_cast<uint32_t>(References.size());
            return true;
        }
    };

    size_t AssetManifest::GetReferenceCount() const noexcept
    {
        return m_ReferenceTable ? m_ReferenceTable->References.size() : 0;
    }

    const AssetCookedReference& AssetManifest::GetReference(size_t index) const noexcept
    {
        return m_ReferenceTable->References[index];
    }

    AssetManifestIndexStats AssetManifest::ComputeIndexStats() const
    {
        AssetManifestIndexStats stats;
        if (!m_ReferenceTable || m_ReferenceTable->Slots.empty())
        {
            return stats;
        }

        const auto& table = *m_ReferenceTable;
        stats.ReferenceCount = table.References.size();
        stats.SlotCount = table.Slots.size();
        const size_t mask = stats.SlotCount - 1;
        for (size_t slot = 0; slot < stats.SlotCount; ++slot)
        {
            if (table.Slots[slot] == 0)
            {
                continue;
            }

            // 線形探索では開始枠から格納枠までの距離に 1 を足すと、調べる枠の数になる。
            const size_t start = table.Hashes[table.Slots[slot] - 1] & mask;
            const size_t probes = ((slot - start) & mask) + 1;
            stats.TotalProbes += probes;
            stats.MaxProbes = (std::max)(stats.MaxProbes, probes);
        }
        return stats;
    }

    void AssetManifest::Reset()
    {
        m_ParseStatus = AssetManifestParseStatus::ParseError;
        m_ParseError.clear();
        m_bLoadAttempted = false;
        m_bLoaded = false;
        m_ReferenceTable.reset();
    }

    bool AssetManifest::LoadFromJsonText(const Container::String &jsonText, Container::AnsiStringView sourceName)
    {
        Reset();
        m_bLoadAttempted = true;

        JsonDocument document;
        Container::String parseError;
        if (!JsonDocument::TryParse(jsonText, document, &parseError))
        {
            Container::AnsiString message("JSON parse failed");
            if (!sourceName.empty())
            {
                message += " in ";
                message += ToAnsiString(sourceName);
            }

            SetParseFailure(AssetManifestParseStatus::ParseError, message);
            return false;
        }

        return LoadFromDocument(document);
    }

    AssetManifestResolveResult AssetManifest::Resolve(Container::AnsiStringView logicalPath,
                                                      AssetKind kind,
                                                      Container::AnsiStringView variant) const
    {
        if (kind == AssetKind::Unknown || logicalPath.empty() || variant.empty())
        {
            return MakeResolveResult(AssetManifestResolveStatus::InvalidRequest);
        }

        Container::AnsiString normalizedLogicalPath;
        if (!IsValidLogicalManifestPath(logicalPath, normalizedLogicalPath))
        {
            return MakeResolveResult(AssetManifestResolveStatus::InvalidRequest);
        }

        if (!m_bLoaded)
        {
            if (m_bLoadAttempted)
            {
                return MakeResolveResult(AssetManifestResolveStatus::InvalidManifest);
            }

            return MakeManifestMissingFallback(normalizedLogicalPath, kind, variant);
        }

        if (m_ReferenceTable && !m_ReferenceTable->Slots.empty())
        {
            const auto& table = *m_ReferenceTable;
            const uint64_t hash = HashReferenceKey(normalizedLogicalPath, kind, variant);
            const size_t slot = table.FindSlot(hash, normalizedLogicalPath, kind, variant);
            if (table.Slots[slot] != 0)
            {
                AssetManifestResolveResult result;
                result.Status = AssetManifestResolveStatus::CookedReferenceFound;
                result.Reference = table.References[table.Slots[slot] - 1];
                return result;
            }
        }

        return MakeResolveResult(AssetManifestResolveStatus::LooseFallbackVariantMissing);
    }

    AssetManifestResolveResult AssetManifest::MakeManifestMissingFallback(Container::AnsiStringView,
                                                                          AssetKind,
                                                                          Container::AnsiStringView)
    {
        return MakeResolveResult(AssetManifestResolveStatus::LooseFallbackManifestMissing);
    }

    AssetFallbackDecision AssetManifest::DecideCookedFailureFallback(const AssetCookedReference &reference,
                                                                     AssetCookedFailureKind failureKind,
                                                                     AssetFallbackMode fallbackMode,
                                                                     Container::AnsiStringView reason)
    {
        AssetFallbackDecision decision;
        decision.FailureKind = failureKind;
        decision.LogicalPath = reference.LogicalPath;
        decision.CookedPackage = reference.CookedPackage;
        decision.EntryName = reference.EntryName;
        decision.Reason = ToAnsiString(reason);

        if (fallbackMode == AssetFallbackMode::DebugAllowLooseFallback)
        {
            decision.Action = AssetFallbackAction::UseLoose;
            decision.bRequiresExplicitLog = true;
            return decision;
        }

        decision.Action = AssetFallbackAction::Fail;
        decision.bRequiresExplicitLog = false;
        return decision;
    }

    bool AssetManifest::LoadFromDocument(const JsonDocument &document)
    {
        const JsonValue root = document.GetRoot();
        if (!root.IsObject())
        {
            SetParseFailure(AssetManifestParseStatus::RootNotObject, Container::AnsiStringView("manifest root must be an object"));
            return false;
        }

        uint32_t manifestVersion = 0;
        if (!TryReadUInt32Member(root, "version", manifestVersion) || manifestVersion != 1)
        {
            SetParseFailure(AssetManifestParseStatus::UnsupportedVersion, Container::AnsiStringView("manifest version must be 1"));
            return false;
        }

        const JsonValue assetsValue = root.FindMember("assets");
        if (!assetsValue.IsArray())
        {
            SetParseFailure(AssetManifestParseStatus::AssetsNotArray, Container::AnsiStringView("manifest assets must be an array"));
            return false;
        }

        auto table = Container::MakeShared<ReferenceTable>();
        table->Reserve(assetsValue.GetArraySize());
        for (size_t index = 0; index < assetsValue.GetArraySize(); ++index)
        {
            const JsonValue assetValue = assetsValue.GetArrayElement(index);
            if (!assetValue.IsObject())
            {
                SetParseFailure(AssetManifestParseStatus::InvalidField, Container::AnsiStringView("asset entry must be an object"));
                return false;
            }

            AssetCookedReference reference;
            Container::AnsiString logicalPath;
            Container::AnsiString cookedPackage;
            Container::AnsiString entryName;
            Container::AnsiString kindText;
            Container::AnsiString sourceHashText;
            Container::AnsiString cookedHashText;

            if (!TryReadStringMember(assetValue, "logical_path", logicalPath) ||
                !TryReadStringMember(assetValue, "kind", kindText) ||
                !TryReadStringMember(assetValue, "source_hash", sourceHashText) ||
                !TryReadStringMember(assetValue, "variant", reference.Variant) ||
                !TryReadStringMember(assetValue, "format", reference.Format) ||
                !TryReadStringMember(assetValue, "cooked_package", cookedPackage) ||
                !TryReadStringMember(assetValue, "entry_name", entryName) ||
                !TryReadStringMember(assetValue, "entry_type", reference.EntryTypeText) ||
                !TryReadStringMember(assetValue, "cooked_hash", cookedHashText) ||
                !TryReadUInt32Member(assetValue, "cooked_version", reference.CookedVersion))
            {
                SetParseFailure(AssetManifestParseStatus::RequiredFieldMissing, Container::AnsiStringView("asset entry is missing a required field or has the wrong type"));
                return false;
            }

            if (!IsValidLogicalManifestPath(logicalPath, reference.LogicalPath) ||
                !IsValidLogicalManifestPath(cookedPackage, reference.CookedPackage) ||
                !IsValidLogicalManifestPath(entryName, reference.EntryName))
            {
                SetParseFailure(AssetManifestParseStatus::InvalidField, Container::AnsiStringView("asset entry has an invalid path"));
                return false;
            }

            if (!TryParseAssetKind(kindText, reference.Kind) || reference.Kind == AssetKind::Unknown)
            {
                SetParseFailure(AssetManifestParseStatus::InvalidField, Container::AnsiStringView("asset entry has an invalid kind"));
                return false;
            }

            if (!TryParseAssetHashHex(sourceHashText, reference.SourceHash) ||
                !TryParseAssetHashHex(cookedHashText, reference.CookedHash))
            {
                SetParseFailure(AssetManifestParseStatus::InvalidField, Container::AnsiStringView("asset entry has an invalid hash"));
                return false;
            }

            if (reference.Variant.empty() || reference.Format.empty())
            {
                SetParseFailure(AssetManifestParseStatus::InvalidField, Container::AnsiStringView("asset entry has an empty variant or format"));
                return false;
            }

            if (!TryParseAssetPackageFourCCText(reference.EntryTypeText, reference.EntryType))
            {
                SetParseFailure(AssetManifestParseStatus::InvalidField, Container::AnsiStringView("asset entry has an invalid entry_type"));
                return false;
            }

            const JsonValue metadata = assetValue.FindMember("metadata");
            const uint32_t splitRole = reference.Format == "nvskel.v1.skeleton"              ? 1
                                       : reference.Format == "nvskel.v1.skinmesh.pnujiw.u32" ? 2
                                       : reference.Format == "nvskel.v1.clips"               ? 3
                                                                                             : 0;
            if (splitRole)
            {
                if (!ReadRigSplitMetadata(metadata, reference, splitRole))
                {
                    SetParseFailure(AssetManifestParseStatus::InvalidField,
                                    Container::AnsiStringView("分離骨格v1のrole/数量metadataが不正です"));
                    return false;
                }
            }
            else if (reference.Kind == AssetKind::Video)
            {
                // fps と duration は人や外部ツール向けの値なので、読み込まずにフレーム数と分数から求め直す。
                auto &video = reference.VideoMetadata;
                if (!metadata.IsObject() ||
                    !TryReadUInt32Member(metadata, "frame_count", video.FrameCount) || video.FrameCount == 0 ||
                    !TryReadUInt32Member(metadata, "fps_numerator", video.FpsNumerator) || video.FpsNumerator == 0 ||
                    !TryReadUInt32Member(metadata, "fps_denominator", video.FpsDenominator) || video.FpsDenominator == 0)
                {
                    SetParseFailure(AssetManifestParseStatus::InvalidField,
                                    Container::AnsiStringView("動画のフレーム数またはフレームレートのmetadataが不正です"));
                    return false;
                }
                reference.bHasVideoMetadata = true;
            }
            else if (reference.Kind == AssetKind::Model && metadata.IsValid())
            {
                if (!metadata.IsObject() ||
                    !TryReadUInt32Member(metadata, "vertex_count", reference.SkeletalMetadata.VertexCount) ||
                    !TryReadUInt32Member(metadata, "index_count", reference.SkeletalMetadata.IndexCount) ||
                    !TryReadUInt32Member(metadata, "joint_count", reference.SkeletalMetadata.JointCount) ||
                    !TryReadUInt32Member(metadata, "clip_count", reference.SkeletalMetadata.ClipCount))
                {
                    SetParseFailure(AssetManifestParseStatus::InvalidField,
                                    Container::AnsiStringView("skeletal metadata is incomplete or invalid"));
                    return false;
                }
                const bool bHasSubmesh = metadata.FindMember("submesh_count").IsValid();
                const bool bHasSlots = metadata.FindMember("material_slot_count").IsValid();
                if (bHasSubmesh || bHasSlots)
                {
                    if (!bHasSubmesh || !bHasSlots ||
                        !TryReadUInt32Member(metadata, "submesh_count", reference.SkeletalMetadata.SubmeshCount) ||
                        !TryReadUInt32Member(metadata, "material_slot_count", reference.SkeletalMetadata.MaterialSlotCount) ||
                        !Skeletal::IsValidSkeletalTableMetadata(reference.SkeletalMetadata.SubmeshCount,
                            reference.SkeletalMetadata.MaterialSlotCount, reference.SkeletalMetadata.IndexCount))
                    {
                        SetParseFailure(AssetManifestParseStatus::InvalidField,
                            Container::AnsiStringView("骨格submesh/材質slotの数量metadataが不正です"));
                        return false;
                    }
                    reference.SkeletalMetadata.bHasSubmeshCounts = true;
                }
                reference.bHasSkeletalMetadata = true;
            }

            reference.SourceHashHex = sourceHashText;
            reference.CookedHashHex = cookedHashText;

            if (!table->AddReference(std::move(reference)))
            {
                SetParseFailure(AssetManifestParseStatus::DuplicateAsset, Container::AnsiStringView("asset entry duplicates logical_path, kind, and variant"));
                return false;
            }
        }

        m_ReferenceTable = std::move(table);
        m_ParseStatus = AssetManifestParseStatus::Success;
        m_ParseError.clear();
        m_bLoadAttempted = true;
        m_bLoaded = true;
        return true;
    }

    void AssetManifest::SetParseFailure(AssetManifestParseStatus status, Container::AnsiStringView message)
    {
        m_ParseStatus = status;
        m_ParseError = ToAnsiString(message);
        m_bLoadAttempted = true;
        m_bLoaded = false;
        m_ReferenceTable.reset();
    }
}

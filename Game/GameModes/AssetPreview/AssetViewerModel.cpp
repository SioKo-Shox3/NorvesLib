// 資産ビューアの集計と表示用の計算を、エンジンの状態に依存せずに行う。
#include "GameModes/AssetPreview/AssetViewerModel.h"

#include "Core/Public/Container/UnorderedSet.h"
#include "Core/Public/Resource/SkeletalGltfData.h"
#include "Core/Public/Resource/SkeletalLimits.h"

using NorvesLib::Core::Container::FixedArray;
using NorvesLib::Core::Container::Span;
using NorvesLib::Core::Container::StringView;
using NorvesLib::Core::Container::UnorderedSet;
using NorvesLib::Core::Container::VariableArray;
using NorvesLib::Core::Skeletal::SkeletalVertex;
using NorvesLib::Math::Vector4;

namespace Game::GameModes
{
    namespace
    {
        // FixedArray の構築は定数式にならないため、メンバの型から要素数を読む。
        template <typename T, size_t N>
        consteval size_t JointIndexCount(FixedArray<T, N> SkeletalVertex::*)
        {
            return N;
        }

        static_assert(kAssetViewerMaxInfluences == JointIndexCount(&SkeletalVertex::JointIndices));

        bool RegisterTextureKey(uint64_t key, UnorderedSet<uint64_t>& seen)
        {
            return key != 0 && seen.insert(key).second;
        }

        TCHAR LowerAscii(TCHAR character)
        {
            if (character >= 'A' && character <= 'Z')
            {
                return static_cast<TCHAR>(character + ('a' - 'A'));
            }
            return character;
        }
    } // namespace

    void BuildAssetViewerBonePairs(Span<const int32_t> parents, VariableArray<AssetViewerBonePair>& out)
    {
        out.clear();
        for (size_t child = 0; child < parents.size(); ++child)
        {
            const int32_t parent = parents[child];
            if (parent < 0 || static_cast<size_t>(parent) >= parents.size() ||
                static_cast<size_t>(parent) == child)
            {
                continue;
            }
            out.push_back({static_cast<uint32_t>(parent), static_cast<uint32_t>(child)});
        }
    }

    AssetViewerAssetSummary SummarizeAssetViewerAsset(const AssetViewerAssetInput& input)
    {
        AssetViewerAssetSummary summary;
        if (input.Indices.bKnown && input.Indices.Value % 3 == 0)
        {
            summary.Triangles = MakeAssetViewerCount(input.Indices.Value / 3);
        }
        summary.Vertices = input.Vertices;
        summary.Submeshes = input.Submeshes;
        summary.MaterialSlots = input.MaterialSlots;
        summary.Joints = input.Joints;
        summary.MaxInfluences = input.MaxInfluences;
        summary.ClipNames = input.ClipNames;
        summary.LoadMilliseconds = input.LoadMilliseconds;

        UnorderedSet<uint64_t> seen;
        for (const auto& texture : input.Textures)
        {
            if (RegisterTextureKey(texture.Key, seen))
            {
                summary.Textures.push_back(texture);
                summary.TextureBytes += texture.EstimatedBytes;
            }
        }
        return summary;
    }

    AssetViewerTotals SumAssetViewerTotals(Span<const AssetViewerAssetSummary> summaries)
    {
        AssetViewerTotals totals;
        totals.AssetCount = summaries.size();
        UnorderedSet<uint64_t> seen;
        for (const auto& summary : summaries)
        {
            totals.Triangles += summary.Triangles.bKnown ? summary.Triangles.Value : 0;
            totals.Vertices += summary.Vertices.bKnown ? summary.Vertices.Value : 0;
            if (!summary.Triangles.bKnown || !summary.Vertices.bKnown)
            {
                totals.bHasUnknown = true;
            }
            for (const auto& texture : summary.Textures)
            {
                if (RegisterTextureKey(texture.Key, seen))
                {
                    totals.TextureBytes += texture.EstimatedBytes;
                }
            }
        }
        return totals;
    }

    AssetViewerLimits GetAssetViewerDefaultLimits()
    {
        return {
            NorvesLib::Core::Skeletal::LegacyMaximumJointCount,
            kAssetViewerMaxInfluences,
            NorvesLib::Core::Skeletal::MaximumMaterialSlotCount,
            NorvesLib::Core::Skeletal::MaximumSubmeshCount
        };
    }

    void CollectAssetViewerLimitViolations(
        const AssetViewerAssetSummary& summary, const AssetViewerLimits& limits,
        VariableArray<AssetViewerLimitViolation>& out)
    {
        out.clear();
        const auto check = [&out](AssetViewerLimitKind kind, AssetViewerCount count, uint64_t limit)
        {
            if (count.bKnown && count.Value > limit)
            {
                out.push_back({kind, count.Value, limit});
            }
        };
        check(AssetViewerLimitKind::Joints, summary.Joints, limits.MaxJoints);
        check(AssetViewerLimitKind::Influences, summary.MaxInfluences, limits.MaxInfluences);
        check(AssetViewerLimitKind::MaterialSlots, summary.MaterialSlots, limits.MaxMaterialSlots);
        check(AssetViewerLimitKind::Submeshes, summary.Submeshes, limits.MaxSubmeshes);
    }

    const char* GetAssetViewerLimitLabel(AssetViewerLimitKind kind)
    {
        switch (kind)
        {
        case AssetViewerLimitKind::Joints:
            return "関節の数";
        case AssetViewerLimitKind::Influences:
            return "1頂点に影響する関節数";
        case AssetViewerLimitKind::MaterialSlots:
            return "材質スロットの数";
        case AssetViewerLimitKind::Submeshes:
            return "サブメッシュの数";
        }
        return "不明";
    }

    AssetViewerChannelParams MakeAssetViewerChannelParams(AssetViewerChannel channel)
    {
        switch (channel)
        {
        case AssetViewerChannel::Red:
            return {Vector4::One, Vector4::UnitX};
        case AssetViewerChannel::Green:
            return {Vector4::One, Vector4::UnitY};
        case AssetViewerChannel::Blue:
            return {Vector4::One, Vector4::UnitZ};
        case AssetViewerChannel::Alpha:
            return {Vector4::One, Vector4::UnitW};
        case AssetViewerChannel::Color:
        default:
            return {Vector4::One, Vector4::Zero};
        }
    }

    Vector4 ApplyAssetViewerChannel(const Vector4& texel, const AssetViewerChannelParams& params)
    {
        Vector4 color = texel;
        if (params.ChannelRow != Vector4::Zero)
        {
            const float value = Vector4::Dot(texel, params.ChannelRow);
            color = Vector4(value, value, value, 1.0f);
        }
        const Vector4& tint = params.Tint;
        return {color.x * tint.x, color.y * tint.y, color.z * tint.z, color.w * tint.w};
    }

    const char* GetAssetViewerChannelLabel(AssetViewerChannel channel)
    {
        switch (channel)
        {
        case AssetViewerChannel::Red:
            return "R";
        case AssetViewerChannel::Green:
            return "G";
        case AssetViewerChannel::Blue:
            return "B";
        case AssetViewerChannel::Alpha:
            return "A";
        case AssetViewerChannel::Color:
        default:
            return "RGBA";
        }
    }

    bool IsAssetViewerTuningGroup(StringView name)
    {
        for (size_t i = 0; i + 2 < name.size(); ++i)
        {
            const TCHAR first = LowerAscii(name[i]);
            if ((first == 'f' && LowerAscii(name[i + 1]) == 'u' && LowerAscii(name[i + 2]) == 'r') ||
                (first == 'w' && LowerAscii(name[i + 1]) == 'e' && LowerAscii(name[i + 2]) == 't'))
            {
                return true;
            }
        }
        return false;
    }
} // namespace Game::GameModes

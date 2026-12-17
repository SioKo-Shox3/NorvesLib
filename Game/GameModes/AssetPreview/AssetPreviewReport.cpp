// 確認ビューアの資産の集計結果と GPU 資源の使用量をそれぞれ 1 行でログに出す。
#include "GameModes/AssetPreview/AssetPreviewReport.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Rendering/RenderResources.h"
#include "GameModes/AssetPreview/AssetPreviewInspection.h"
#include "GameModes/AssetPreview/AssetPreviewSkeletal.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"

namespace Game::GameModes
{
    using NorvesLib::Core::Container::StringBuilder;
    using NorvesLib::Core::Container::StringView;

    // UTF-8 のまま、値に含まれる区切り文字と制御文字だけをバイト単位で符号化する。
    void AppendAssetPreviewReportValue(StringBuilder& line, StringView value)
    {
        constexpr char hex[] = "0123456789ABCDEF";
        for (char ch : value)
        {
            const auto byte = static_cast<unsigned char>(ch);
            if (byte <= 0x20 || byte == 0x7F || ch == '"' || ch == '|' || ch == ';' || ch == '=' || ch == '%')
            {
                line.Append('%').Append(hex[byte >> 4]).Append(hex[byte & 0x0F]);
            }
            else
            {
                line.Append(ch);
            }
        }
    }

    namespace
    {
        namespace Keys = AssetPreviewReportKeys;

        // 検査結果の表示名には番号が付き、空の名前も置き換わるので、資産に記録された名前を使う。
        void AppendClipNames(StringBuilder& line, const NorvesLib::Core::SkeletalAssetResource* asset)
        {
            bool bHasClip = false;
            const size_t count = asset ? asset->GetClipCount() : 0;
            for (size_t i = 0; i < count; ++i)
            {
                const auto clip = asset->GetClip(i);
                if (!clip)
                {
                    continue;
                }
                if (bHasClip)
                {
                    line.Append('|');
                }
                const StringView name = clip->GetClip().Name;
                // クリップがない場合の clips=none と区別するため、名前が none なら先頭の n を符号化する。
                if (name == StringView("none"))
                {
                    line.Append("%6Eone");
                }
                else
                {
                    AppendAssetPreviewReportValue(line, name);
                }
                bHasClip = true;
            }
            if (!bHasClip)
            {
                line.Append("none");
            }
        }

        void AppendCount(StringBuilder& line, const char* key, AssetViewerCount count)
        {
            line.Append(' ').Append(key).Append('=');
            if (count.bKnown)
            {
                line.AppendFormat("%llu", count.Value);
            }
            else
            {
                line.Append("unknown");
            }
        }

        const char* LimitKey(AssetViewerLimitKind kind)
        {
            switch (kind)
            {
            case AssetViewerLimitKind::Joints:
                return Keys::Joints;
            case AssetViewerLimitKind::Influences:
                return Keys::Influences;
            case AssetViewerLimitKind::MaterialSlots:
                return Keys::MaterialSlots;
            case AssetViewerLimitKind::Submeshes:
                return Keys::Submeshes;
            }
            return "unknown";
        }
    } // namespace

    void LogAssetPreviewAssetReport(NorvesLib::Core::Rendering::RenderResources& resources,
                                    const AssetPreviewReportInput& input)
    {
        AssetViewerAssetInput asset;
        const auto* skeletal = input.bSkeletal && input.pSkeletal ? input.pSkeletal->Asset.get() : nullptr;
        if (!input.bSkeletal)
        {
            InspectAssetPreviewStaticModel(resources.MegaGeometry(), input.MegaMesh, resources, asset);
        }
        else if (skeletal)
        {
            InspectAssetPreviewSkeletal(*skeletal, input.pSkinnedMesh, resources, asset);
        }
        asset.LoadMilliseconds = input.LoadMilliseconds;
        const auto summary = SummarizeAssetViewerAsset(asset);
        NorvesLib::Core::Container::VariableArray<AssetViewerLimitViolation> violations;
        CollectAssetViewerLimitViolations(summary, GetAssetViewerDefaultLimits(), violations);

        StringBuilder line(Keys::Asset);
        line.Append(' ').Append(Keys::Path).Append('=');
        AppendAssetPreviewReportValue(line, input.Path);
        line.AppendFormat(" %s=%s %s=%u", Keys::Kind, input.bSkeletal ? "skeletal" : "model", Keys::Version,
                          input.Version);
        AppendCount(line, Keys::Triangles, summary.Triangles);
        AppendCount(line, Keys::Vertices, summary.Vertices);
        AppendCount(line, Keys::Joints, input.bSkeletal ? summary.Joints : MakeAssetViewerCount(0));

        line.Append(' ').Append(Keys::Clips).Append('=');
        AppendClipNames(line, skeletal);

        line.Append(' ').Append(Keys::LoadMilliseconds).Append('=');
        if (summary.LoadMilliseconds >= 0.0)
        {
            line.AppendFormat("%.3f", summary.LoadMilliseconds);
        }
        else
        {
            line.Append("none");
        }

        line.Append(' ').Append(Keys::Violations).Append('=');
        if (violations.empty())
        {
            line.Append("none");
        }
        for (size_t i = 0; i < violations.size(); ++i)
        {
            if (i != 0)
            {
                line.Append(';');
            }
            const auto& violation = violations[i];
            line.AppendFormat("%s:%llu:%llu", LimitKey(violation.Kind), violation.Value, violation.Limit);
        }
        LOG_INFO("%s", line.ToString().c_str());
    }

    void LogAssetViewerResources(NorvesLib::Core::Rendering::RenderResources& resources, const char* trigger,
                                 const NorvesLib::Core::Container::String& path, uint32_t version)
    {
        const auto stats = resources.GetResourceStats();
        StringBuilder line(Keys::Resources);
        line.Append(' ').Append(Keys::Trigger).Append('=');
        AppendAssetPreviewReportValue(line, trigger);
        line.Append(' ').Append(Keys::Path).Append('=');
        AppendAssetPreviewReportValue(line, path.empty() ? StringView("-") : StringView(path));
        line.AppendFormat(" %s=%u %s=%u %s=%u", Keys::Version, version, Keys::Textures, stats.TextureCount,
                          Keys::Buffers, stats.BufferCount);
        line.AppendFormat(" %s=%zu %s=%zu", Keys::TextureBytes, stats.TextureBytes, Keys::BufferBytes,
                          stats.TotalBufferMemory);
        line.AppendFormat(" %s=%zu %s=%zu %s=%zu", Keys::Materials, resources.Materials().GetCount(),
                          Keys::Meshes, resources.Meshes().GetCount(), Keys::Models,
                          resources.MegaGeometry().GetModelCount());
        LOG_INFO("%s", line.ToString().c_str());
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

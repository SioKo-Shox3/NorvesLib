#include "RHI/DeviceSelectionPolicy.h"

#include <cstdio>

namespace NorvesLib::RHI
{
    namespace
    {
        using Core::Container::String;

        // 種別の順位。小さいほど優先する（離散 0 < 統合 1 < 仮想・CPU・その他 2）。
        uint32_t KindRank(PhysicalDeviceKind kind) noexcept
        {
            switch (kind)
            {
            case PhysicalDeviceKind::Discrete:
                return 0;
            case PhysicalDeviceKind::Integrated:
                return 1;
            default:
                return 2;
            }
        }

        void AppendTag(String& reasons, const char* tag)
        {
            if (!reasons.empty())
            {
                reasons += ",";
            }
            reasons += tag;
        }

        // 必須の条件を見て、欠けたものの札を返す。空なら適合。
        String CollectRejectTags(const PhysicalDeviceCandidate& candidate, const DeviceSelectionCriteria& criteria)
        {
            String reasons;
            if (!candidate.bHasRequiredQueues)
            {
                AppendTag(reasons, "no_required_queues");
            }
            if (!candidate.bHasSwapchain)
            {
                AppendTag(reasons, "no_swapchain");
            }
            if (!candidate.bSamplerAnisotropy)
            {
                AppendTag(reasons, "no_sampler_anisotropy");
            }
            if (!candidate.bFillModeNonSolid)
            {
                AppendTag(reasons, "no_fill_mode_non_solid");
            }

            // variant の上位ビットは見ず、(major, minor) で比べる。
            const uint32_t major = (candidate.ApiVersion >> 22) & 0x7Fu;
            const uint32_t minor = (candidate.ApiVersion >> 12) & 0x3FFu;
            if (major < criteria.MinApiMajor || (major == criteria.MinApiMajor && minor < criteria.MinApiMinor))
            {
                char tag[64];
                std::snprintf(tag, sizeof(tag), "api_below_%u_%u", criteria.MinApiMajor, criteria.MinApiMinor);
                AppendTag(reasons, tag);
            }

            if (!criteria.bAllowIntegrated && candidate.Kind != PhysicalDeviceKind::Discrete)
            {
                AppendTag(reasons, "integrated_not_allowed");
            }
            return reasons;
        }

        // a が b より優先されるなら true。同点なら false（番号の小さい先の候補を残す）。
        bool IsBetterCandidate(const PhysicalDeviceCandidate& a, const PhysicalDeviceCandidate& b) noexcept
        {
            const uint32_t rankA = KindRank(a.Kind);
            const uint32_t rankB = KindRank(b.Kind);
            if (rankA != rankB)
            {
                return rankA < rankB;
            }
            if (a.DeviceLocalHeapBytes != b.DeviceLocalHeapBytes)
            {
                return a.DeviceLocalHeapBytes > b.DeviceLocalHeapBytes;
            }
            if (a.bRayTracing != b.bRayTracing)
            {
                return a.bRayTracing;
            }
            return false;
        }
    } // namespace

    namespace Detail
    {
        const char* ToString(PhysicalDeviceKind kind) noexcept
        {
            switch (kind)
            {
            case PhysicalDeviceKind::Discrete:
                return "discrete";
            case PhysicalDeviceKind::Integrated:
                return "integrated";
            case PhysicalDeviceKind::Virtual:
                return "virtual";
            case PhysicalDeviceKind::Cpu:
                return "cpu";
            default:
                return "other";
            }
        }

        DeviceSelectionResult SelectPhysicalDevice(
            const Core::Container::VariableArray<PhysicalDeviceCandidate>& candidates,
            const DeviceSelectionCriteria& criteria)
        {
            DeviceSelectionResult result;
            const size_t count = candidates.size();
            if (count == 0)
            {
                result.bPreferredOutOfRange = criteria.PreferredDevice >= 0;
                result.Reason = "no_suitable_device";
                return result;
            }

            result.RejectReasons.reserve(count);
            bool bAnySuitable = false;
            for (const PhysicalDeviceCandidate& candidate : candidates)
            {
                result.RejectReasons.push_back(CollectRejectTags(candidate, criteria));
                bAnySuitable = bAnySuitable || result.RejectReasons.back().empty();
            }

            if (!bAnySuitable)
            {
                result.Reason = "no_suitable_device";
                if (criteria.PreferredDevice >= 0)
                {
                    result.bPreferredOutOfRange = static_cast<size_t>(criteria.PreferredDevice) >= count;
                    result.bPreferredRejected = !result.bPreferredOutOfRange;
                }
                return result;
            }

            // 自動へ戻したときに理由の先頭へ付ける札。
            char prefix[96] = {};
            if (criteria.PreferredDevice >= 0)
            {
                const size_t preferred = static_cast<size_t>(criteria.PreferredDevice);
                if (preferred >= count)
                {
                    result.bPreferredOutOfRange = true;
                    std::snprintf(prefix, sizeof(prefix), "preferred_out_of_range index=%d ", criteria.PreferredDevice);
                }
                else if (result.RejectReasons[preferred].empty())
                {
                    result.SelectedIndex = criteria.PreferredDevice;
                    char reason[64];
                    std::snprintf(reason, sizeof(reason), "preferred index=%d", criteria.PreferredDevice);
                    result.Reason = reason;
                }
                else
                {
                    result.bPreferredRejected = true;
                    std::snprintf(prefix, sizeof(prefix), "preferred_rejected index=%d ", criteria.PreferredDevice);
                }
            }

            const bool bSelectedPreferred = result.SelectedIndex >= 0;
            if (!bSelectedPreferred)
            {
                size_t best = count;
                for (size_t index = 0; index < count; ++index)
                {
                    if (!result.RejectReasons[index].empty())
                    {
                        continue;
                    }
                    if (best == count || IsBetterCandidate(candidates[index], candidates[best]))
                    {
                        best = index;
                    }
                }

                const PhysicalDeviceCandidate& chosen = candidates[best];
                result.SelectedIndex = static_cast<int32_t>(best);
                char reason[192];
                std::snprintf(reason, sizeof(reason), "%sauto kind=%s vram_mib=%llu rt=%d",
                    prefix,
                    ToString(chosen.Kind),
                    static_cast<unsigned long long>(chosen.DeviceLocalHeapBytes / (1024ull * 1024ull)),
                    chosen.bRayTracing ? 1 : 0);
                result.Reason = reason;
            }

            // 条件を満たしたが選ばれなかった候補には、選定方法に応じた理由を付ける。
            for (size_t index = 0; index < count; ++index)
            {
                if (static_cast<int32_t>(index) == result.SelectedIndex)
                {
                    continue;
                }
                if (result.RejectReasons[index].empty())
                {
                    result.RejectReasons[index] = bSelectedPreferred ? "not_preferred" : "lower_rank";
                }
            }
            return result;
        }
    } // namespace Detail

} // namespace NorvesLib::RHI

#pragma once
#include "Animation/RigBindingTypes.h"
#include "Asset/AssetManifest.h"
#include "Asset/CookedSkinMeshV1.h"
namespace NorvesLib::Tools::AssetCook::Detail
{
    // 未知のプロファイルでは既定の上限を保ち、判定はパーサーに任せる。
    [[nodiscard]] constexpr Core::Skeletal::RigV1Limits RigLimitsForProfile(uint32_t profileValue) noexcept
    {
        Core::Skeletal::RigV1Limits limits;
        const auto maxJoints = Core::Skeletal::RigProfileMaximumJoints(Core::Skeletal::RigImportProfile(profileValue));
        if (maxJoints != 0)
        {
            limits.MaxJoints = maxJoints;
        }
        return limits;
    }

    struct RigSplitCookSettings
    {
        Core::Skeletal::RigImportProfile Profile;
        Core::Skeletal::RigV1Limits Limits;
    };

    // asset-set の骨格を分割して cook するときのプロファイルと上限を返す。
    [[nodiscard]] constexpr RigSplitCookSettings GetAssetSetRigSplitSettings() noexcept
    {
        constexpr auto profile = Core::Skeletal::RigImportProfile::StaticRootFrame256;
        return {profile, RigLimitsForProfile(uint32_t(profile))};
    }

    [[nodiscard]] bool InspectCookedRigPayload(Core::Container::AnsiStringView format,
                                               Core::Container::Span<const uint8_t> bytes, uint32_t profile,
                                               Core::Asset::AssetRigSplitMetadata& out,
                                               Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook::Detail

#pragma once

#include "PackWriter.h"
#include "SingleAssetCook.h"
#include "Container/Map.h"
#include "Container/Set.h"

namespace NorvesLib::Tools::AssetCook
{
    inline constexpr const char* PackUnits[] = {"world_cell", "terrain_tile", "character", "shared"};

    struct PackAsset
    {
        Core::Container::AnsiString Location;
        SingleAssetCookRequest Request;
        PackCompression Compression = PackCompression::Default;
        Core::Container::Map<Core::Container::AnsiString, PackCompression> GeneratedCompression;
    };

    struct PackDefinition
    {
        Core::Container::AnsiString Name, Unit, RelativePath;
        Core::Container::VariableArray<PackAsset> Assets;
        Core::Container::Set<Core::Container::AnsiString> EntryKeys;
    };

    struct PackSpec
    {
        Core::Container::VariableArray<PackDefinition> Packs;
        Core::Container::Set<Core::Container::AnsiString> AssetKeys;
    };

    Core::Container::AnsiString PackAssetKey(const Core::Container::AnsiString& logicalPath,
                                            const Core::Container::AnsiString& kind,
                                            const Core::Container::AnsiString& variant);

    bool ReadPackSpec(const std::filesystem::path& path, const std::filesystem::path& sourceRoot,
                      const std::filesystem::path& manifest, PackSpec& spec, Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook

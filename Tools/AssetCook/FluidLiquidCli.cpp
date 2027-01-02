// 液体の記述から出力名を決め、計算の進み具合をコマごとに表示する。
#include "FluidLiquidCli.h"

#include "Asset/CookedMeshSequenceFormat.h"
#include "AssetCookLegacyOptions.h"
#include "FluidLiquidBaker.h"
#include "NativeCookPath.h"

#include <charconv>
#include <iostream>

namespace NorvesLib::Tools::AssetCook::Detail
{
    namespace
    {
        constexpr Core::Container::AnsiStringView Prefix = "fluid-liquid:";
    } // namespace

    bool IsFluidLiquidGenerate(Core::Container::AnsiStringView generate)
    {
        return generate.substr(0, Prefix.size()) == Prefix;
    }

    bool ParseFluidLiquidThreads(Core::Container::AnsiStringView value, uint32_t& threads)
    {
        uint32_t count = 0;
        const auto parsed = std::from_chars(value.begin(), value.end(), count);
        if (parsed.ec != std::errc{} || parsed.ptr != value.end() || count < 1 || count > 64)
        {
            return false;
        }
        threads = count;
        return true;
    }

    const char* ApplyFluidLiquidDefaults(CookOptions& options)
    {
        using Core::Container::AnsiString;
        const auto path = options.Generate.substr(Prefix.size());
        options.InputPath = Core::Gltf::MakeNativeSourcePath(path);
        AnsiString filename;
        if (options.InputPath.filename().empty() || !EncodeCookPathUtf8(options.InputPath.filename(), filename))
        {
            return "fluid-liquid: の後に液体の記述ファイルのパスを指定してください。";
        }

        // 記述を開く前に出力先を決めるため、複合拡張子を除いたファイル名を使う。
        const auto name = filename.substr(0, filename.find('.'));
        const auto parent = options.InputPath.parent_path();
        if (options.PackagePath.empty())
        {
            options.PackagePath = parent / Core::Gltf::MakeNativeSourcePath(name + ".nvpkg");
        }
        if (options.ManifestPath.empty())
        {
            options.ManifestPath = parent / Core::Gltf::MakeNativeSourcePath(name + ".manifest.json");
        }
        const auto entry = name + ".nvvat";
        if (options.EntryName.empty())
        {
            options.EntryName = entry.c_str();
        }
        if (options.LogicalPath.empty())
        {
            options.LogicalPath = "world/";
            options.LogicalPath += entry.c_str();
        }
        if (options.Kind.empty())
        {
            options.Kind = "world";
        }
        if (options.Format.empty())
        {
            options.Format = Core::Asset::CookedMeshSequenceFormatV0::ManifestFormat;
        }
        if (options.EntryTypeText.empty())
        {
            options.EntryTypeText = "Vat0";
        }
        return nullptr;
    }

    void PrintFluidLiquidFrame(const FluidLiquidFrameReport& frame)
    {
        std::cout << "FLUID_LIQUID_FRAME index=" << frame.Index << " seconds=" << frame.Seconds
                  << " particles=" << frame.ParticleCount << " vertices=" << frame.VertexCount
                  << " triangles=" << frame.TriangleCount << " source_triangles=" << frame.SourceTriangleCount
                  << " bytes=" << frame.OutputBytes << std::endl;
    }
} // namespace NorvesLib::Tools::AssetCook::Detail

// ファー材質の参照先を検査し、テクスチャのハッシュを含む NVMAT を作る。
#include "FurMaterialCooker.h"

#include "Asset/CookedTextureFormat.h"
#include "Asset/FurMaterialJson.h"
#include "Container/PointerTypes.h"

#include <iterator>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Asset::CookedTextureColorSpace;
        using Pixel = Core::Asset::CookedTexturePixelFormat;
        using Slot = Core::Asset::FurMaterialTextureSlot;

        struct TextureRule
        {
            Slot Target;
            const char* Name;
            const char* Format;
            const char* Alternative = nullptr;
        };

        // albedo は NVTEX が扱えるすべての sRGB 形式を受け付ける。
        constexpr TextureRule Rules[] = {
            {Slot::Albedo, "albedo", "nvtex.*.srgb"},
            {Slot::Normal, "normal", "nvtex.v0.rgba8.linear", "nvtex.v0.2.bc5.linear"},
            {Slot::Length, "length", "nvtex.v0.r8.linear"},
            {Slot::Flow, "flow", "nvtex.v0.rg8.linear"},
            {Slot::DensityClump, "densityClump", "nvtex.v0.rg8.linear"},
            {Slot::Region, "region", "nvtex.v0.r8.linear"},
        };
        static_assert(std::size(Rules) == Core::Asset::FurMaterialTextureSlotCount);

        // ヘッダから実際の形式を組み立て、manifest の表記と照合する。
        const char* PixelName(Pixel pixel)
        {
            switch (pixel)
            {
            case Pixel::R8UNorm: return "r8";
            case Pixel::RG8UNorm: return "rg8";
            case Pixel::RGBA8UNorm: return "rgba8";
            case Pixel::BC1: return "bc1";
            case Pixel::BC3: return "bc3";
            case Pixel::BC4: return "bc4";
            case Pixel::BC5: return "bc5";
            case Pixel::BC6H: return "bc6h";
            case Pixel::BC7: return "bc7";
            case Pixel::R16UNorm: return "r16";
            case Pixel::RGBA16F: return "rgba16f";
            case Pixel::RG16UNorm: return "rg16";
            }
            return "unknown";
        }

        bool ResolveTexture(const TextureRule& rule, const FurMaterialTextureResolver& resolve,
                            Core::Asset::FurMaterialTextureReference& reference, AnsiString& error)
        {
            FurMaterialTextureSource source;
            AnsiString reason;
            const auto fail = [&](const AnsiString& detail, bool srgb = false)
            {
                error = AnsiString(rule.Name) + " (" + reference.LogicalPath + ") に必要な形式は " + rule.Format;
                if (rule.Alternative)
                {
                    error += " または ";
                    error += rule.Alternative;
                }
                error += " です。";
                error += detail;
                if (rule.Target != Slot::Albedo && (srgb || source.Format.find(".srgb") != AnsiString::npos))
                {
                    error += "sRGB のテクスチャを線形の形式で焼き直してください。";
                }
                return false;
            };
            if (!resolve.IsBound() || !resolve(reference.LogicalPath, source, reason))
            {
                return fail("実際の形式を取得できません。" + reason);
            }

            auto bytes = Core::Container::MakeShared<Core::Asset::AssetBlob::ByteArray>(std::move(source.NvtexBytes));
            const auto parsed = Core::Asset::ParseCookedTexture(Core::Asset::AssetBlob::FromOwnedBytes(bytes), false);
            if (!parsed.Succeeded())
            {
                return fail("manifest の形式は " + source.Format + " ですが、NVTEX を読み取れません。");
            }
            const auto& texture = parsed.Texture;
            const bool srgb = texture.ColorSpace == CookedTextureColorSpace::SRGB;
            AnsiString actual("nvtex.v0.");
            if (texture.VersionMinor != 0)
            {
                actual += static_cast<char>('0' + texture.VersionMinor);
                actual += '.';
            }
            actual += PixelName(texture.PixelFormat);
            actual += srgb ? ".srgb" : ".linear";

            const bool matches = rule.Target == Slot::Albedo ? srgb :
                actual == rule.Format || (rule.Alternative && actual == rule.Alternative);
            if (!matches || source.Format != actual)
            {
                return fail("manifest の形式は " + source.Format + "、NVTEX の形式は " + actual + " です。", srgb);
            }
            if (source.CookedHash == 0)
            {
                return fail("実際の形式は " + actual + " ですが、cooked_hash が 0 です。");
            }
            reference.CookedHash = source.CookedHash;
            return true;
        }
    }

    bool CookFurMaterialToNvmat(Core::Container::Span<const uint8_t> json, const FurMaterialTextureResolver& resolve,
                                FurMaterialCookResult& out, AnsiString& error)
    {
        out = {};
        error.clear();
        Core::Asset::FurMaterialDesc material;
        if (!Core::Asset::ParseFurMaterialJson(json, material, error))
        {
            return false;
        }
        for (const auto& rule : Rules)
        {
            auto& reference = material.Textures[static_cast<uint32_t>(rule.Target)];
            if (!reference.LogicalPath.empty() && !ResolveTexture(rule, resolve, reference, error))
            {
                return false;
            }
        }

        FurMaterialCookResult result;
        if (Core::Asset::WriteCookedFurMaterial(material, result.NvmatBytes) !=
            Core::Asset::CookedFurMaterialWriteStatus::Success)
        {
            error = "材質を NVMAT に書き込めません。";
            return false;
        }
        auto parsed = Core::Asset::ParseCookedFurMaterial(Core::Asset::AssetBlob::CopyBytes(result.NvmatBytes));
        if (!parsed.Succeeded())
        {
            error = "書き込んだ NVMAT を読み直せません。";
            error += Core::Asset::GetCookedFurMaterialParseStatusName(parsed.Status);
            return false;
        }
        result.Material = std::move(parsed.Material);
        result.SourceHash = Core::Asset::ComputeAssetPackagePayloadHash(json.data(), json.size());
        out = std::move(result);
        return true;
    }
}

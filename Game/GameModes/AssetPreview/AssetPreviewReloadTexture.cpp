// 確認ビューアで試行のマニフェストから NVTEX の画素を取り出し、ARM の各成分を分ける。
#include "GameModes/AssetPreview/AssetPreviewReloadTexture.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Platform/PlatformFile.h"

#include <utility>

namespace Game::GameModes::AssetPreviewReloadTexture
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::Container;

    const char* ReadManifest(Asset::AssetSystem& assets, const String& manifestPath)
    {
        VariableArray<uint8_t> bytes;
        if (!Platform::ReadFileBytes(manifestPath, bytes).bSuccess)
        {
            return "manifest_read_failed";
        }

        const String text(StringView(bytes.empty() ? "" : reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (!assets.LoadManifestFromJsonText(text, AnsiStringView(manifestPath.data(), manifestPath.size())))
        {
            return "manifest_parse_failed";
        }
        return nullptr;
    }

    Rgba8Result ReadRgba8(const Asset::AssetSystem& assets, const String& logicalPath)
    {
        const AnsiStringView path(logicalPath.data(), logicalPath.size());
        const auto variant = assets.FindCookedVariant(path, Asset::AssetKind::Texture);
        if (variant.ShouldUseLooseFallback())
        {
            return {Status::Missing, {}};
        }
        if (!variant.ShouldUseCooked())
        {
            return {Status::Invalid, {}};
        }

        const auto resolved = assets.ResolveAsset(path, Asset::AssetKind::Texture);
        if (!resolved.UsedCooked())
        {
            return {Status::Invalid, {}};
        }
        auto parsed = Asset::ParseCookedTexture(resolved.Blob);
        const auto& texture = parsed.Texture;
        if (!parsed.Succeeded() || texture.PixelFormat != Asset::CookedTexturePixelFormat::RGBA8UNorm ||
            texture.LayerCount != 1)
        {
            return {Status::Invalid, {}};
        }

        const auto pixels = texture.GetMipBytes(0);
        if (pixels.empty() || pixels.size() % 4 != 0 ||
            pixels.size() / 4 != static_cast<uint64_t>(texture.Width) * texture.Height)
        {
            return {Status::Invalid, {}};
        }

        return {Status::Loaded, std::move(parsed.Texture)};
    }

    void SplitArm(Span<const uint8_t> pixels, VariableArray<uint8_t>& outAO,
                  VariableArray<uint8_t>& outRoughness, VariableArray<uint8_t>& outMetallic)
    {
        const size_t count = pixels.size() / 4;
        outAO.resize(count);
        outRoughness.resize(count);
        outMetallic.resize(count);
        for (size_t i = 0; i < count; ++i)
        {
            outAO[i] = pixels[4 * i];
            outRoughness[i] = pixels[4 * i + 1];
            outMetallic[i] = pixels[4 * i + 2];
        }
    }
} // namespace Game::GameModes::AssetPreviewReloadTexture

#endif

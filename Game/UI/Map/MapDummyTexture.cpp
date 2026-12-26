// 格子地図の座標変換と画素を作り、ミップ付きテクスチャの作成を要求する。
#include "UI/Map/MapDummyTexture.h"

#include "Rendering/RenderResources.h"
#include <algorithm>
#include <bit>
#include <utility>

namespace Game::UI::Map
{
    namespace
    {
        namespace Rendering = NorvesLib::Core::Rendering;
        namespace Scene = NorvesLib::Core::Scene;

        uint32_t ImageSize(const MapDummyDesc& desc)
        {
            return std::max(1u, desc.SizePx);
        }
    }

    Scene::MapTransform MakeDummyMapTransform(const MapDummyDesc& desc)
    {
        const uint32_t size = ImageSize(desc);
        Scene::MapTransform transform;
        transform.WorldMinX = desc.CenterX - desc.HalfExtentMeters;
        transform.WorldMaxX = desc.CenterX + desc.HalfExtentMeters;
        transform.WorldMinZ = desc.CenterZ - desc.HalfExtentMeters;
        transform.WorldMaxZ = desc.CenterZ + desc.HalfExtentMeters;
        transform.PixelSizeMeters = 2.0 * desc.HalfExtentMeters / size;
        transform.UpAxis = Scene::MapAxis::PositiveZ;
        transform.RightAxis = Scene::MapAxis::NegativeX;
        transform.ImageWidth = size;
        transform.ImageHeight = size;
        return transform;
    }

    void BuildDummyMapPixels(const MapDummyDesc& desc, Container::VariableArray<uint8_t>& out)
    {
        constexpr uint8_t background[] = {92, 104, 84, 255};
        constexpr uint8_t minorLine[] = {120, 132, 110, 255};
        constexpr uint8_t majorLine[] = {150, 160, 136, 255};
        constexpr uint8_t border[] = {40, 44, 38, 255};

        const uint32_t size = ImageSize(desc);
        const uint64_t pixelCount = static_cast<uint64_t>(size) * size;
        if (pixelCount > out.max_size() / 4)
        {
            out.clear();
            return;
        }
        out.resize(pixelCount * 4);
        const uint32_t spacing = desc.GridSpacingPx;
        const uint64_t majorSpacing = static_cast<uint64_t>(spacing) * desc.MajorGridEvery;
        auto* pixel = out.data();
        for (uint32_t y = 0; y < size; ++y)
        {
            for (uint32_t x = 0; x < size; ++x)
            {
                const uint8_t* color = background;
                if (x < 2 || y < 2 || size - x <= 2 || size - y <= 2)
                {
                    color = border;
                }
                else if (majorSpacing != 0)
                {
                    if (x % majorSpacing < 2 || y % majorSpacing < 2)
                    {
                        color = majorLine;
                    }
                    else if (x % spacing == 0 || y % spacing == 0)
                    {
                        color = minorLine;
                    }
                }
                pixel = std::copy_n(color, 4, pixel);
            }
        }
    }

    uint32_t RequestDummyMapTexture(Rendering::TextureResources& textures, const MapDummyDesc& desc,
                                    NorvesLib::Core::Delegate<void, Rendering::TextureHandle> onReady)
    {
        const uint32_t size = ImageSize(desc);
        // 非同期作成では、画像 1 枚のバイト数が uint32_t に収まる必要がある。
        if (!textures.IsAcceptingAsyncTextureRequests() || static_cast<uint64_t>(size) * size > UINT32_MAX / 4)
        {
            return 0;
        }

        Rendering::TextureCreateInfo info;
        info.Width = size;
        info.Height = size;
        info.MipLevels = static_cast<uint32_t>(std::bit_width(size));
        info.PixelFormat = Rendering::TextureCreateInfo::Format::RGBA8_SRGB;
        info.Type = Rendering::TextureType::Texture2D;
        info.DebugName = "MapDummy";

        Container::VariableArray<uint8_t> pixels;
        BuildDummyMapPixels(desc, pixels);
        return textures.CreateTextureAsyncFromPixels(info, std::move(pixels), std::move(onReady));
    }
}

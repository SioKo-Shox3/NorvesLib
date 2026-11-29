// UI の領域を画素から UV に変換し、画像を RGBA テクスチャとして登録する。
#include "UI/UiAtlas.h"

#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Rendering/GpuResourceTypes.h"
#include "Rendering/RenderResources.h"
#include "Text/JsonDocument.h"
#include "stb_image.h"
#include <climits>

namespace NorvesLib::Core::UI
{
    namespace
    {
        bool ReadPixels(const JsonValue& value, uint32_t (&pixels)[4])
        {
            if (value.GetArraySize() != 4)
            {
                return false;
            }
            for (size_t i = 0; i < 4; ++i)
            {
                const auto number = value.GetArrayElement(i);
                if (!number.IsIntegerLiteral() || number.AsNumber() < 0 || number.AsNumber() > UINT32_MAX)
                {
                    return false;
                }
                pixels[i] = number.AsUInt32();
            }
            return true;
        }

        bool ReadInsets(const JsonValue& value, UiInsets& out)
        {
            if (!value.IsValid())
            {
                return true;
            }
            uint32_t px[4];
            if (!ReadPixels(value, px))
            {
                return false;
            }
            out = {float(px[0]), float(px[1]), float(px[2]), float(px[3])};
            return true;
        }

        Rendering::TextureHandle LoadImage(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                                           const Container::AnsiString& path, uint32_t width, uint32_t height)
        {
            const auto image = reader.Read(path);
            if (!image.Succeeded() || image.Blob.IsEmpty() || image.Blob.GetSize() > INT_MAX)
            {
                NORVES_LOG_ERROR("UiAtlas", "画像を読み込めません。path=%s width=%u height=%u", path.c_str(), width, height);
                return {};
            }

            int decodedWidth = 0;
            int decodedHeight = 0;
            Container::TUniquePtr<stbi_uc, decltype(&stbi_image_free)> pixels(
                stbi_load_from_memory(image.Blob.GetData(), static_cast<int>(image.Blob.GetSize()),
                                      &decodedWidth, &decodedHeight, nullptr, 4), stbi_image_free);
            if (!pixels)
            {
                NORVES_LOG_ERROR("UiAtlas", "画像を展開できません。path=%s width=%u height=%u", path.c_str(), width, height);
                return {};
            }
            if (width != static_cast<uint32_t>(decodedWidth) || height != static_cast<uint32_t>(decodedHeight))
            {
                NORVES_LOG_ERROR("UiAtlas", "画像と領域表の寸法が異なります。path=%s image=%dx%d json=%ux%u",
                                 path.c_str(), decodedWidth, decodedHeight, width, height);
                return {};
            }

            Rendering::TextureCreateInfo info;
            info.Width = width;
            info.Height = height;
            info.PixelFormat = Rendering::TextureCreateInfo::Format::RGBA8_UNORM;
            info.DebugName = "UI.Atlas";
            const auto handle = textures.CreateTexture(info, pixels.get(), static_cast<size_t>(width) * height * 4);
            if (!handle.IsValid())
            {
                NORVES_LOG_ERROR("UiAtlas", "テクスチャを登録できません。path=%s width=%u height=%u", path.c_str(), width, height);
            }
            return handle;
        }
    }

    bool UiAtlas::ParseJson(const Container::String& jsonText)
    {
        JsonDocument document;
        return !IsValid() && JsonDocument::TryParse(jsonText, document) && ReadRegions(document.GetRoot());
    }

    bool UiAtlas::ReadRegions(const JsonValue& root)
    {
        const auto version = root.FindMember("version");
        const auto regions = root.FindMember("regions");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1 || !regions.IsObject())
        {
            LOG_WARNING("UI の領域表には version 1 と regions オブジェクトが必要です");
            return false;
        }
        const auto& path = root.FindMember("image").AsString();
        const auto widthValue = root.FindMember("width");
        const auto heightValue = root.FindMember("height");
        const uint32_t width = widthValue.AsUInt32();
        const uint32_t height = heightValue.AsUInt32();
        if (path.empty() || path.find('\0') != path.npos || !widthValue.IsIntegerLiteral() || !heightValue.IsIntegerLiteral() ||
            width == 0 || height == 0)
        {
            LOG_WARNING("UI の画像パスまたは寸法が不正です。image=%s width=%u height=%u", path.c_str(), width, height);
            return false;
        }

        m_Regions.clear();
        m_Regions.reserve(regions.GetObjectSize());
        m_ImagePath = path;
        m_Width = width;
        m_Height = height;
        for (size_t i = 0; i < regions.GetObjectSize(); ++i)
        {
            const auto& name = regions.GetMemberName(i);
            const auto value = regions.GetMemberValue(i);
            uint32_t rect[4];
            UiAtlasRegion region;
            if (name.empty() || name.find('\0') != name.npos || FindRegion(name) ||
                !ReadPixels(value.FindMember("rect"), rect) || rect[2] == 0 || rect[3] == 0 ||
                rect[0] > width || rect[2] > width - rect[0] || rect[1] > height || rect[3] > height - rect[1] ||
                !ReadInsets(value.FindMember("border"), region.BorderPx) || !ReadInsets(value.FindMember("padding"), region.PaddingPx))
            {
                LOG_WARNING("UI の領域を除外しました。名前・画素矩形・余白を確認してください。region=%s image=%s size=%ux%u",
                            name.c_str(), path.c_str(), width, height);
                continue;
            }
            const UiRect source{float(rect[0]), float(rect[1]), float(rect[2]), float(rect[3])};
            region.SourcePx = source;
            if (name == "white")
            {
                region.UVRect = {(source.X + 0.5f) / width, (source.Y + 0.5f) / height, 0.0f, 0.0f};
            }
            else
            {
                region.UVRect = {source.X / width, source.Y / height, source.Width / width, source.Height / height};
            }
            region.bValid = true;
            m_Regions.push_back({name, region});
        }
        return true;
    }

    bool UiAtlas::Load(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                       Container::AnsiStringView jsonPath)
    {
        if (IsValid())
        {
            NORVES_LOG_ERROR("UiAtlas", "読み直す前に登録済みの画像を解放してください。image=%s size=%ux%u",
                             m_ImagePath.c_str(), m_Width, m_Height);
            return false;
        }
        const auto file = reader.Read(jsonPath);
        JsonDocument document;
        if (!file.Succeeded() || !JsonDocument::TryParseUtf8(file.Blob.GetSpan(), document) || !ReadRegions(document.GetRoot()))
        {
            NORVES_LOG_ERROR("UiAtlas", "UI の領域表を読み込めません。path=%s", Container::AnsiString(jsonPath).c_str());
            return false;
        }
        m_Texture = LoadImage(reader, textures, m_ImagePath, m_Width, m_Height);
        if (!m_Texture.IsValid())
        {
            Shutdown(textures);
            return false;
        }
        return true;
    }

    void UiAtlas::Shutdown(Rendering::TextureResources& textures)
    {
        if (m_Texture.IsValid())
        {
            textures.ReleaseTexture(m_Texture);
            m_Texture = {};
        }
        m_Regions.clear();
        m_ImagePath.clear();
        m_Width = 0;
        m_Height = 0;
    }

    const UiAtlasRegion* UiAtlas::FindRegion(Container::AnsiStringView name) const
    {
        for (const auto& entry : m_Regions)
        {
            if (name == Container::AnsiStringView(entry.Name))
            {
                return &entry.Region;
            }
        }
        return nullptr;
    }

    const UiAtlasRegion& UiAtlas::GetWhiteRegion() const
    {
        static const UiAtlasRegion empty;
        const auto* region = FindRegion("white");
        return region ? *region : empty;
    }
}

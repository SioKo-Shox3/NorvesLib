// 入力グリフのセルを検証して UV に変換し、対応する画像をテクスチャに登録する。
#include "Resource/InputGlyphSet.h"

#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Rendering/GpuResourceTypes.h"
#include "Rendering/RenderResources.h"
#include "Text/JsonDocument.h"
#include "stb_image.h"
#include <algorithm>
#include <climits>

namespace NorvesLib::Core::Input
{
    namespace
    {
        bool ReadDimension(const JsonValue& root, const char* key, uint32_t& out)
        {
            const auto value = root.FindMember(key);
            out = value.AsUInt32();
            if (!value.IsIntegerLiteral() || out == 0)
            {
                NORVES_LOG_ERROR("InputGlyphSet", "画像とセルの寸法には正の整数が必要です。key=%s type=%u number=%g text='%s'",
                                 key, static_cast<unsigned>(value.GetType()), value.AsNumber(), value.AsString().c_str());
                return false;
            }
            return true;
        }

        bool IsCellIndex(const JsonValue& value)
        {
            return value.IsIntegerLiteral() && value.AsNumber() >= 0 && value.AsNumber() <= UINT32_MAX;
        }

        Rendering::TextureHandle LoadImage(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                                           const Container::AnsiString& path, uint32_t width, uint32_t height)
        {
            const auto image = reader.Read(path);
            if (!image.Succeeded() || image.Blob.IsEmpty() || image.Blob.GetSize() > INT_MAX)
            {
                NORVES_LOG_ERROR("InputGlyphSet", "画像を読み込めません。path=%s width=%u height=%u", path.c_str(), width, height);
                return {};
            }

            int decodedWidth = 0;
            int decodedHeight = 0;
            Container::TUniquePtr<stbi_uc, decltype(&stbi_image_free)> pixels(
                stbi_load_from_memory(image.Blob.GetData(), static_cast<int>(image.Blob.GetSize()),
                                      &decodedWidth, &decodedHeight, nullptr, 4), stbi_image_free);
            if (!pixels)
            {
                NORVES_LOG_ERROR("InputGlyphSet", "画像を展開できません。path=%s width=%u height=%u", path.c_str(), width, height);
                return {};
            }
            if (width != static_cast<uint32_t>(decodedWidth) || height != static_cast<uint32_t>(decodedHeight))
            {
                NORVES_LOG_ERROR("InputGlyphSet", "画像とグリフ表の寸法が異なります。path=%s image=%dx%d json=%ux%u",
                                 path.c_str(), decodedWidth, decodedHeight, width, height);
                return {};
            }

            Rendering::TextureCreateInfo info;
            info.Width = width;
            info.Height = height;
            info.PixelFormat = Rendering::TextureCreateInfo::Format::RGBA8_UNORM;
            info.DebugName = "UI.InputGlyphs";
            const auto handle = textures.CreateTexture(info, pixels.get(), static_cast<size_t>(width) * height * 4);
            if (!handle.IsValid())
            {
                NORVES_LOG_ERROR("InputGlyphSet", "テクスチャを登録できません。path=%s width=%u height=%u", path.c_str(), width, height);
            }
            return handle;
        }
    }

    bool InputGlyphSet::TryParseFamily(Container::AnsiStringView text, EInputGlyphFamily& out)
    {
        if (text.compare("keyboard") == 0)
        {
            out = EInputGlyphFamily::Keyboard;
        }
        else if (text.compare("mouse") == 0)
        {
            out = EInputGlyphFamily::Mouse;
        }
        else if (text.compare("gamepad_generic") == 0)
        {
            out = EInputGlyphFamily::GamepadGeneric;
        }
        else
        {
            return false;
        }
        return true;
    }

    const InputGlyph* InputGlyphSet::GlyphTable::FindGlyph(Container::AnsiStringView id) const
    {
        for (const auto& glyph : Glyphs)
        {
            if (id == Container::AnsiStringView(glyph.Id))
            {
                return &glyph;
            }
        }
        return nullptr;
    }

    bool InputGlyphSet::GlyphTable::Read(const JsonValue& root)
    {
        const auto version = root.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1)
        {
            NORVES_LOG_ERROR("InputGlyphSet", "グリフ表には整数の version 1 が必要です。type=%u number=%g text='%s'",
                             static_cast<unsigned>(version.GetType()), version.AsNumber(), version.AsString().c_str());
            return false;
        }
        AtlasPath = root.FindMember("atlas").AsString();
        if (AtlasPath.empty() || AtlasPath.find('\0') != AtlasPath.npos)
        {
            NORVES_LOG_ERROR("InputGlyphSet", "画像のパスが不正です。atlas='%s' length=%zu", AtlasPath.c_str(), AtlasPath.size());
            return false;
        }
        if (!ReadDimension(root, "width", Width) || !ReadDimension(root, "height", Height) ||
            !ReadDimension(root, "cell_width", CellWidth) || !ReadDimension(root, "cell_height", CellHeight))
        {
            return false;
        }
        UnassignedLabel = root.FindMember("unassigned_label").AsString();
        if (UnassignedLabel.empty())
        {
            NORVES_LOG_ERROR("InputGlyphSet", "unassigned_label に空でない文字列が必要です。atlas=%s", AtlasPath.c_str());
            return false;
        }
        const auto entries = root.FindMember("glyphs");
        if (!entries.IsArray())
        {
            NORVES_LOG_ERROR("InputGlyphSet", "glyphs には配列が必要です。atlas=%s type=%u",
                             AtlasPath.c_str(), static_cast<unsigned>(entries.GetType()));
            return false;
        }

        Glyphs.reserve(entries.GetArraySize());
        for (size_t i = 0; i < entries.GetArraySize(); ++i)
        {
            const auto entry = entries.GetArrayElement(i);
            const auto& id = entry.FindMember("id").AsString();
            if (id.empty() || !std::all_of(id.begin(), id.end(), [](unsigned char ch) { return ch != 0 && ch <= 0x7f; }))
            {
                NORVES_LOG_ERROR("InputGlyphSet", "グリフの ID に空でない ASCII 名が必要です。glyphs[%zu] id='%s'", i, id.c_str());
                return false;
            }
            if (FindGlyph(id))
            {
                NORVES_LOG_ERROR("InputGlyphSet", "グリフの ID が重複しています。glyphs[%zu] id=%s", i, id.c_str());
                return false;
            }
            InputGlyph glyph;
            glyph.Id = id;
            const auto& family = entry.FindMember("family").AsString();
            if (!TryParseFamily(family, glyph.Family))
            {
                NORVES_LOG_ERROR("InputGlyphSet", "入力装置の種類が不正です。id=%s family='%s'", id.c_str(), family.c_str());
                return false;
            }
            const auto cell = entry.FindMember("cell");
            const auto x = cell.GetArrayElement(0);
            const auto y = cell.GetArrayElement(1);
            if (cell.GetArraySize() != 2 || !IsCellIndex(x) || !IsCellIndex(y))
            {
                NORVES_LOG_ERROR("InputGlyphSet", "cell には 0 以上の整数を 2 つ指定してください。id=%s count=%zu x=%g y=%g",
                                 id.c_str(), cell.GetArraySize(), x.AsNumber(), y.AsNumber());
                return false;
            }
            glyph.CellX = x.AsUInt32();
            glyph.CellY = y.AsUInt32();
            // 完全に収まる列数・行数と先に比較し、画素への変換時の桁あふれを防ぐ。
            if (glyph.CellX >= Width / CellWidth || glyph.CellY >= Height / CellHeight)
            {
                NORVES_LOG_ERROR("InputGlyphSet", "セルが画像の範囲外です。id=%s cell=[%u,%u] cell_size=%ux%u atlas_size=%ux%u",
                                 id.c_str(), glyph.CellX, glyph.CellY, CellWidth, CellHeight, Width, Height);
                return false;
            }
            glyph.Label = entry.FindMember("label").AsString();
            if (glyph.Label.empty())
            {
                NORVES_LOG_ERROR("InputGlyphSet", "label に空でない文字列が必要です。id=%s", id.c_str());
                return false;
            }
            glyph.UVRect = {float(glyph.CellX * CellWidth) / Width, float(glyph.CellY * CellHeight) / Height,
                            float(CellWidth) / Width, float(CellHeight) / Height};
            Glyphs.push_back(std::move(glyph));
        }
        return true;
    }

    bool InputGlyphSet::ParseJson(const Container::String& jsonText)
    {
        if (IsValid())
        {
            NORVES_LOG_ERROR("InputGlyphSet", "表を読み直す前に登録済みの画像を解放してください。atlas=%s", m_Table.AtlasPath.c_str());
            return false;
        }
        JsonDocument document;
        Container::String error;
        if (!JsonDocument::TryParse(jsonText, document, &error))
        {
            NORVES_LOG_ERROR("InputGlyphSet", "グリフ表の JSON が不正です。detail=%s", error.c_str());
            return false;
        }
        GlyphTable table;
        if (!table.Read(document.GetRoot()))
        {
            return false;
        }
        m_Table = std::move(table);
        return true;
    }

    bool InputGlyphSet::Load(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                             Container::AnsiStringView jsonPath)
    {
        if (IsValid())
        {
            NORVES_LOG_ERROR("InputGlyphSet", "読み直す前に登録済みの画像を解放してください。atlas=%s", m_Table.AtlasPath.c_str());
            return false;
        }
        const auto file = reader.Read(jsonPath);
        if (!file.Succeeded())
        {
            NORVES_LOG_ERROR("InputGlyphSet", "グリフ表を読み込めません。path=%s", Container::AnsiString(jsonPath).c_str());
            return false;
        }
        auto bytes = file.Blob.GetSpan();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = bytes.subspan(3);
        }
        JsonDocument document;
        Container::String error;
        if (!JsonDocument::TryParseUtf8(bytes, document, &error))
        {
            NORVES_LOG_ERROR("InputGlyphSet", "グリフ表の JSON が不正です。path=%s detail=%s",
                             Container::AnsiString(jsonPath).c_str(), error.c_str());
            return false;
        }
        GlyphTable table;
        if (!table.Read(document.GetRoot()))
        {
            return false;
        }
        const auto texture = LoadImage(reader, textures, table.AtlasPath, table.Width, table.Height);
        if (!texture.IsValid())
        {
            return false;
        }
        m_Table = std::move(table);
        m_Texture = texture;
        return true;
    }

    void InputGlyphSet::Shutdown(Rendering::TextureResources& textures)
    {
        if (IsValid())
        {
            textures.ReleaseTexture(m_Texture);
            m_Texture = {};
        }
        m_Table = {};
    }
}

// 入力装置ごとのグリフを ID から引くための画像とセルの表を定義する。
#pragma once

#include "Container/StringView.h"
#include "Math/Vector4.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Rendering/RenderTypes.h"

namespace NorvesLib::Core
{
    class JsonValue;
    namespace Asset { class AssetFileReader; }
}

namespace NorvesLib::Core::Input
{
    enum class EInputGlyphFamily : uint8_t
    {
        Keyboard,
        Mouse,
        GamepadGeneric
    };

    struct InputGlyph
    {
        Container::AnsiString Id;
        EInputGlyphFamily Family = EInputGlyphFamily::Keyboard;
        uint32_t CellX = 0;
        uint32_t CellY = 0;
        Container::String Label;
        Math::Vector4 UVRect{0.0f, 0.0f, 0.0f, 0.0f}; ///< UV の左上と幅・高さ。
    };

    /// GameThread 専用。起動時に画像とグリフの表を同期で読み込む。
    class InputGlyphSet
    {
    public:
        static constexpr const char* kDefaultJsonPath = "UI/InputGlyphs/input_glyphs.json";
        InputGlyphSet() = default;
        InputGlyphSet(const InputGlyphSet&) = delete;
        InputGlyphSet& operator=(const InputGlyphSet&) = delete;

        /// 表だけを解析する。失敗時とテクスチャ登録中は前の表を保つ。
        bool ParseJson(const Container::String& jsonText);
        /// 読み直すときは、先に登録元を渡して Shutdown する。
        bool Load(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                  Container::AnsiStringView jsonPath = kDefaultJsonPath);
        void Shutdown(Rendering::TextureResources& textures);
        bool IsValid() const { return m_Texture.IsValid(); }
        bool HasTable() const { return !m_Table.Glyphs.empty(); }
        Rendering::TextureHandle GetTexture() const { return m_Texture; }
        uint32_t GetWidth() const { return m_Table.Width; }
        uint32_t GetHeight() const { return m_Table.Height; }
        uint32_t GetCellWidth() const { return m_Table.CellWidth; }
        uint32_t GetCellHeight() const { return m_Table.CellHeight; }
        const Container::AnsiString& GetAtlasPath() const { return m_Table.AtlasPath; }
        const Container::String& GetUnassignedLabel() const { return m_Table.UnassignedLabel; }
        const InputGlyph* FindGlyph(Container::AnsiStringView id) const { return m_Table.FindGlyph(id); }
        const Container::VariableArray<InputGlyph>& GetGlyphs() const { return m_Table.Glyphs; }
        static bool TryParseFamily(Container::AnsiStringView text, EInputGlyphFamily& out);

    private:
        struct GlyphTable
        {
            Container::AnsiString AtlasPath;
            uint32_t Width = 0;
            uint32_t Height = 0;
            uint32_t CellWidth = 0;
            uint32_t CellHeight = 0;
            Container::String UnassignedLabel;
            Container::VariableArray<InputGlyph> Glyphs;

            bool Read(const JsonValue& root);
            const InputGlyph* FindGlyph(Container::AnsiStringView id) const;
        };

        GlyphTable m_Table;
        Rendering::TextureHandle m_Texture;
    };
}

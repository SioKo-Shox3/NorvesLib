// 文字のスタイル表を読み、スタイルごとの文字の atlas と組版を持つ。
#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Text/FontAtlasTextMetrics.h"
#include "Text/TextLayout.h"

namespace NorvesLib::Core
{
    class JsonValue;
    class StringTable;
}

namespace NorvesLib::Core::UI
{
    /// GameThread 専用。起動時に各スタイルの実効画素数で文字の atlas を同期で焼く。
    /// Build の前に使う言語の文字列表を読み込む。訳文から収録するのは読み込み済みの言語の文字だけ。
    /// 実行時の言語や倍率の差し替えは G15-GR69-ASYNC-ATLAS で扱う。
    class UiTextStyles
    {
    public:
        static constexpr const char* kDefaultJsonPath = "UI/ui_text_styles.json";
        UiTextStyles() = default;
        UiTextStyles(const UiTextStyles&) = delete;
        UiTextStyles& operator=(const UiTextStyles&) = delete;

        /// スタイル定義だけを読む。構築済みのスタイルがあれば false を返す。
        bool ParseJson(const Container::String& jsonText);
        /// 一つでも焼ければ成功。構築後に再び呼ぶには先に登録元を渡して Shutdown する。
        bool Build(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                   const StringTable& strings, float uiScale, Container::AnsiStringView jsonPath = kDefaultJsonPath);
        void Shutdown(Rendering::TextureResources& textures);
        static uint32_t ComputeEffectivePx(float basePx, float uiScale);
        float GetBakedUiScale() const { return m_BakedUiScale; }
        bool HasStyle(Container::AnsiStringView style) const;
        const FontAtlas* GetAtlas(Container::AnsiStringView style) const;
        const ITextMetrics* GetMetrics(Container::AnsiStringView style) const;
        uint32_t GetEffectivePx(Container::AnsiStringView style) const;
        /// 結果は同じスタイルへの次の Layout または Shutdown まで有効。未構築なら nullptr。
        const TextLayoutResult* Layout(Container::AnsiStringView style, Container::AnsiStringView utf8,
                                       const TextLayoutSettings& settings);

    private:
        struct StyleDefinition
        {
            Container::AnsiString Name;
            Container::VariableArray<Container::AnsiString> Faces;
            Container::VariableArray<Container::AnsiString> CharsetPrefixes;
            float BasePx = 0.0f;
        };

        struct BakedStyle
        {
            Container::AnsiString Name;
            uint32_t EffectivePx = 0;
            Container::TSharedPtr<FontAtlas> Atlas;
            FontAtlasTextMetrics Metrics;
            TextLayoutCache Cache;
        };

        bool ReadStyles(const JsonValue& root);
        BakedStyle* FindBakedStyle(Container::AnsiStringView name) const;
        Container::VariableArray<StyleDefinition> m_Definitions;
        Container::VariableArray<Container::TUniquePtr<BakedStyle>> m_BakedStyles;
        float m_BakedUiScale = 0.0f;
    };
}

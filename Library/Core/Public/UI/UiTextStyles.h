// 文字のスタイル表を読み、スタイルごとの文字の atlas と組版を持つ。
#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/GpuResourceTypes.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Resource/FontAtlas.h"
#include "Text/FontAtlasTextMetrics.h"
#include "Text/TextLayout.h"

namespace NorvesLib::Core
{
    class JsonValue;
    class StringTable;
}

namespace NorvesLib::Core::UI
{
    /// 1 スタイル分の焼きの入力。GameThread で文字列表から集める。
    struct UiFontBakeInput
    {
        Container::AnsiString Style;
        FontAtlasDesc Desc;
    };

    /// ワーカーが焼いた 1 スタイル分の結果。atlas にテクスチャを登録してから GameThread で差し替える。
    struct UiFontBakeResult
    {
        Container::AnsiString Style;
        uint32_t EffectivePx = 0;
        Container::TSharedPtr<FontAtlas> Atlas;
        Container::TUniquePtr<FontAtlasTextMetrics> Metrics;
        bool bSucceeded = false;
    };

    /// 差し替えで外れた atlas。描画中のフレームが終わってから呼び出し側が Atlas->Shutdown(textures) で解放する。
    struct UiRetiredFont
    {
        Container::TSharedPtr<FontAtlas> Atlas;
    };

    /// 起動時は読み込み済みの言語の文字列表から、各スタイルの実効画素数で atlas を同期で焼く。
    /// 実行時に言語や倍率を変えるときは、UiFontService が CollectBakeInputs、ワーカーでの BakeCpu、
    /// 描画資源を更新できる窓でのテクスチャ作成、ReplaceBakedStyles の順に進める。
    /// 外れた atlas の解放は、描画中のフレームが終わってから呼び出し側が行う。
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
        /// 別のテクスチャ登録先が設定済みなら false を返す。
        bool Build(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                   const StringTable& strings, float uiScale, Container::AnsiStringView jsonPath = kDefaultJsonPath);
        /// 文字のテクスチャの登録先を設定する。別の登録先が設定済みなら変更せず false を返す。
        bool BindTextures(const Rendering::TextureResources& textures);
        /// GameThread で入力を集める。bAllStyles が false なら実効画素数が変わらないスタイルを省く。
        bool CollectBakeInputs(const StringTable& strings, float uiScale, bool bAllStyles,
                               Container::VariableArray<UiFontBakeInput>& out) const;
        /// GPU に触れずに焼く。入力と同じ順で、失敗したスタイルも結果に含める。
        static void BakeCpu(const Container::VariableArray<UiFontBakeInput>& inputs, const Asset::AssetFileReader& reader,
                            Container::VariableArray<UiFontBakeResult>& out);
        static Rendering::TextureCreateInfo MakeAtlasTextureCreateInfo(const FontAtlas& atlas);
        /// GameThread で登録済みの結果を反映し、外れた atlas を outRetired に追記する。
        /// textureClearSerial は結果のテクスチャを登録した時の消去番号。差し替えないスタイルの番号は維持する。
        void ReplaceBakedStyles(Container::VariableArray<UiFontBakeResult>&& results, float uiScale,
                                uint64_t textureClearSerial, Container::VariableArray<UiRetiredFont>& outRetired);
        void Shutdown(Rendering::TextureResources& textures);
        static uint32_t ComputeEffectivePx(float basePx, float uiScale);
        float GetBakedUiScale() const { return m_BakedUiScale; }
        float GetBakedUiScale(Container::AnsiStringView style) const;
        bool HasDefinitions() const { return !m_Definitions.empty(); }
        bool HasStyle(Container::AnsiStringView style) const;
        /// 資源の消去で登録が消えた atlas は、焼き直して差し替えるまで nullptr を返す。
        const FontAtlas* GetAtlas(Container::AnsiStringView style) const;
        /// 資源の消去で登録が消えた atlas は、焼き直して差し替えるまで無効なハンドルを返す。
        Rendering::TextureHandle GetTextureHandle(Container::AnsiStringView style) const;
        /// スタイルの atlas を登録した時の資源の消去番号を取得する。
        bool TryGetTextureClearSerial(Container::AnsiStringView style, uint64_t& outSerial) const;
        /// 登録先の現在の消去番号を取得する。登録先がなければ false を返す。
        bool TryGetCurrentTextureClearSerial(uint64_t& outSerial) const;
        const ITextMetrics* GetMetrics(Container::AnsiStringView style) const;
        uint32_t GetEffectivePx(Container::AnsiStringView style) const;
        /// 結果は同じスタイルへの次の Layout、差し替え、または Shutdown まで有効。未構築なら nullptr。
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
            Container::TUniquePtr<FontAtlasTextMetrics> Metrics;
            float BakedUiScale = 0.0f;
            uint64_t TextureClearSerial = 0;
            TextLayoutCache Cache;
        };

        bool ReadStyles(const JsonValue& root);
        BakedStyle* FindBakedStyle(Container::AnsiStringView name) const;
        /// テクスチャの登録先が未設定か、指定した登録先と同じなら true を返す。
        bool CanBindTextures(const Rendering::TextureResources& textures) const;
        bool IsTextureCurrent(const BakedStyle& style) const;
        const Rendering::TextureResources* m_Textures = nullptr;
        Container::VariableArray<StyleDefinition> m_Definitions;
        Container::VariableArray<Container::TUniquePtr<BakedStyle>> m_BakedStyles;
        float m_BakedUiScale = 0.0f;
    };
}

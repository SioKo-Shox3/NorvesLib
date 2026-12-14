// UI の atlas の画像と領域表を読み、領域を引けるようにする。
#pragma once

#include "Container/StringView.h"
#include "Math/Vector4.h"
#include "Rendering/RenderResourcesFwd.h"
#include "Rendering/RenderTypes.h"
#include "UI/UiTypes.h"

namespace NorvesLib::Core
{
    class JsonValue;
    namespace Asset { class AssetFileReader; }
}

namespace NorvesLib::Core::UI
{
    struct UiAtlasRegion
    {
        UiRect SourcePx;          ///< 画像左上を原点とする画素矩形。
        UiInsets BorderPx;        ///< 9 スライスの枠の幅。
        UiInsets PaddingPx;       ///< 枠の外端から内容までの余白。
        Math::Vector4 UVRect{0.0f, 0.0f, 0.0f, 0.0f}; ///< UV の左上と幅・高さ。
        bool bValid = false;
    };

    /// GameThread 専用。起動時に画像と領域表を同期で読み込む。
    class UiAtlas
    {
    public:
        static constexpr const char* kDefaultJsonPath = "UI/ui_atlas.json";
        UiAtlas() = default;
        UiAtlas(const UiAtlas&) = delete;
        UiAtlas& operator=(const UiAtlas&) = delete;

        /// 領域表だけを解析する。テクスチャの登録中は既存の表を保ち false を返す。
        bool ParseJson(const Container::String& jsonText);
        /// 登録中の再読み込みは false を返す。読み直す前に登録元を渡して Shutdown する。
        bool Load(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                  Container::AnsiStringView jsonPath = kDefaultJsonPath);
        void Shutdown(Rendering::TextureResources& textures);
        bool IsValid() const { return m_Texture.IsValid(); }
        Rendering::TextureHandle GetTexture() const { return m_Texture; }
        uint32_t GetWidth() const { return m_Width; }
        uint32_t GetHeight() const { return m_Height; }
        const UiAtlasRegion* FindRegion(Container::AnsiStringView name) const;
        const UiAtlasRegion& GetWhiteRegion() const;

    private:
        struct NamedRegion
        {
            Container::AnsiString Name;
            UiAtlasRegion Region;
        };

        bool ReadRegions(const JsonValue& root);
        Container::VariableArray<NamedRegion> m_Regions;
        Container::AnsiString m_ImagePath;
        uint32_t m_Width = 0;
        uint32_t m_Height = 0;
        Rendering::TextureHandle m_Texture;
    };
}

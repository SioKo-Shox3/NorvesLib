// 起動時に文字スタイルの atlas を焼き、スタイルごとの寸法と組版キャッシュを提供する。
#include "UI/UiTextStyles.h"

#include "Asset/AssetFileReader.h"
#include "Container/UnorderedSet.h"
#include "Logging/LogMacros.h"
#include "Resource/FontAtlas.h"
#include "Resource/FontFaceCache.h"
#include "Text/JsonDocument.h"
#include "Text/StringTable.h"
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace NorvesLib::Core::UI
{
    namespace
    {
        bool ReadStringArray(const JsonValue& array, bool allowEmptyString, Container::VariableArray<Container::AnsiString>& out)
        {
            if (!array.IsArray())
            {
                return false;
            }
            for (size_t i = 0; i < array.GetArraySize(); ++i)
            {
                const auto item = array.GetArrayElement(i);
                const auto& text = item.AsString();
                if (!item.IsString() || (!allowEmptyString && text.empty()) || text.find('\0') != text.npos)
                {
                    return false;
                }
                out.push_back(text);
            }
            return true;
        }

#if NORVES_ENABLE_CORE_TEXT && NORVES_ENABLE_LOGGING
        size_t CountBakedGlyphs(const FontAtlas& atlas, const FontAtlasDesc& desc)
        {
            // 複数の文字が同じ代替字形を返す場合は、その字形を一度だけ数える。
            Container::UnorderedSet<const FontAtlasGlyph*> glyphs;
            const auto count = [&](uint32_t cp)
            {
                const auto& glyph = atlas.GetGlyph(cp);
                if (glyph.bValid)
                {
                    glyphs.insert(&glyph);
                }
            };
            if (desc.Codepoints.empty())
            {
                for (uint32_t cp = 0x20; cp <= 0x7e; ++cp)
                {
                    count(cp);
                }
            }
            else
            {
                for (uint32_t cp : desc.Codepoints)
                {
                    count(cp);
                }
                // FontAtlas は指定集合にこれらの代替候補を追加する。
                count('?');
                count(0x25a1);
                count(0xfffd);
            }
            return glyphs.size();
        }
#endif
    }

    bool UiTextStyles::ParseJson(const Container::String& jsonText)
    {
        JsonDocument document;
        return m_BakedStyles.empty() && JsonDocument::TryParse(jsonText, document) && ReadStyles(document.GetRoot());
    }

    bool UiTextStyles::ReadStyles(const JsonValue& root)
    {
        const auto version = root.FindMember("version");
        const auto styles = root.FindMember("styles");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1 || !styles.IsObject())
        {
            LOG_WARNING("文字スタイル表には version 1 と styles オブジェクトが必要です");
            return false;
        }
        m_Definitions.clear();
        m_Definitions.reserve(styles.GetObjectSize());
        for (size_t i = 0; i < styles.GetObjectSize(); ++i)
        {
            const auto& name = styles.GetMemberName(i);
            const auto value = styles.GetMemberValue(i);
            const double basePx = value.FindMember("basePx").AsNumber();
            StyleDefinition definition;
            if (name.empty() || name.find('\0') != name.npos || !(basePx > 0 && basePx <= FLT_MAX) ||
                !ReadStringArray(value.FindMember("faces"), false, definition.Faces) || definition.Faces.empty() ||
                !ReadStringArray(value.FindMember("charsetPrefixes"), true, definition.CharsetPrefixes) ||
                std::any_of(m_Definitions.begin(), m_Definitions.end(), [&](const StyleDefinition& entry) { return entry.Name == name; }))
            {
                LOG_WARNING("文字スタイルの定義が不正または重複しています。style=%s basePx=%g", name.c_str(), basePx);
                continue;
            }
            definition.Name = name;
            definition.BasePx = static_cast<float>(basePx);
            m_Definitions.push_back(std::move(definition));
        }
        return true;
    }

    uint32_t UiTextStyles::ComputeEffectivePx(float basePx, float uiScale)
    {
        const double px = std::round(static_cast<double>(basePx) * uiScale);
        if (!(px >= 1.0))
        {
            return 1;
        }
        return px >= UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(px);
    }

    bool UiTextStyles::Build(const Asset::AssetFileReader& reader, Rendering::TextureResources& textures,
                             const StringTable& strings, float uiScale, Container::AnsiStringView jsonPath)
    {
#if !NORVES_ENABLE_CORE_TEXT
        (void)reader;
        (void)textures;
        (void)strings;
        (void)uiScale;
        (void)jsonPath;
        LOG_WARNING("文字機能が無効なため UI の文字スタイルを構築できません");
        return false;
#else
        if (!m_BakedStyles.empty())
        {
            LOG_WARNING("文字スタイルを再構築する前に Shutdown を呼んでください");
            return false;
        }
        if (!std::isfinite(uiScale))
        {
            LOG_WARNING("文字スタイルの UI 倍率には有限値が必要です。uiScale=%g", uiScale);
            return false;
        }
        const auto file = reader.Read(jsonPath);
        JsonDocument document;
        if (!file.Succeeded() || !JsonDocument::TryParseUtf8(file.Blob.GetSpan(), document) || !ReadStyles(document.GetRoot()))
        {
            NORVES_LOG_ERROR("UiTextStyles", "文字スタイル表を読み込めません。path=%s", Container::AnsiString(jsonPath).c_str());
            return false;
        }

        // Bind は行寸法を保存するため、フォントデータの共有はこの構築中だけでよい。
        FontFaceCache faceCache;
        m_BakedStyles.reserve(m_Definitions.size());
        for (const auto& definition : m_Definitions)
        {
            FontAtlasDesc desc;
            desc.Faces = definition.Faces;
            desc.PixelHeight = ComputeEffectivePx(definition.BasePx, uiScale);
            desc.AtlasWidth = 0;
            Container::VariableArray<uint32_t> collected;
            for (const auto& prefix : definition.CharsetPrefixes)
            {
                strings.CollectCodepoints(collected, prefix);
                // 接頭辞間で重複した文字の整列・一意化は FontAtlas に任せる。
                desc.Codepoints.insert(desc.Codepoints.end(), collected.begin(), collected.end());
            }

            auto style = Container::MakeUnique<BakedStyle>();
            style->Name = definition.Name;
            style->EffectivePx = desc.PixelHeight;
            style->Atlas = Container::MakeShared<FontAtlas>();
            if (!style->Atlas->BuildCpu(desc, reader, &faceCache) || !style->Atlas->Upload(textures) ||
                !style->Metrics.Bind(style->Atlas, desc, reader, &faceCache))
            {
                style->Atlas->Shutdown(textures);
                LOG_WARNING("文字スタイルを構築できません。style=%s px=%u", style->Name.c_str(), style->EffectivePx);
                continue;
            }
            LOG_INFO("文字スタイルを構築しました。style=%s px=%u atlas=%ux%u glyphs=%zu",
                     style->Name.c_str(), style->EffectivePx, style->Atlas->GetWidth(), style->Atlas->GetHeight(),
                     CountBakedGlyphs(*style->Atlas, desc));
            m_BakedStyles.push_back(std::move(style));
        }
        m_Definitions.clear();
        if (m_BakedStyles.empty())
        {
            return false;
        }
        m_BakedUiScale = uiScale;
        return true;
#endif
    }

    void UiTextStyles::Shutdown(Rendering::TextureResources& textures)
    {
        for (auto& style : m_BakedStyles)
        {
            style->Cache.Clear();
            style->Metrics.Unbind();
            style->Atlas->Shutdown(textures);
        }
        m_BakedStyles.clear();
        m_Definitions.clear();
        m_BakedUiScale = 0.0f;
    }

    UiTextStyles::BakedStyle* UiTextStyles::FindBakedStyle(Container::AnsiStringView name) const
    {
        for (const auto& style : m_BakedStyles)
        {
            if (name == Container::AnsiStringView(style->Name))
            {
                return style.get();
            }
        }
        return nullptr;
    }

    bool UiTextStyles::HasStyle(Container::AnsiStringView style) const
    {
        return FindBakedStyle(style) != nullptr;
    }

    const FontAtlas* UiTextStyles::GetAtlas(Container::AnsiStringView style) const
    {
        const auto* baked = FindBakedStyle(style);
        return baked ? baked->Atlas.get() : nullptr;
    }

    const ITextMetrics* UiTextStyles::GetMetrics(Container::AnsiStringView style) const
    {
        const auto* baked = FindBakedStyle(style);
        return baked ? &baked->Metrics : nullptr;
    }

    uint32_t UiTextStyles::GetEffectivePx(Container::AnsiStringView style) const
    {
        const auto* baked = FindBakedStyle(style);
        return baked ? baked->EffectivePx : 0;
    }

    const TextLayoutResult* UiTextStyles::Layout(Container::AnsiStringView style, Container::AnsiStringView utf8,
                                                 const TextLayoutSettings& settings)
    {
        auto* baked = FindBakedStyle(style);
        return baked ? &baked->Cache.GetOrLayout(utf8, baked->Metrics, settings) : nullptr;
    }
}

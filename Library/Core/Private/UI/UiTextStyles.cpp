// 文字スタイルの atlas を焼き、描画用のテクスチャと組版キャッシュをスタイルごとに管理する。
#include "UI/UiTextStyles.h"

#include "Asset/AssetFileReader.h"
#include "Container/UnorderedSet.h"
#include "Logging/LogMacros.h"
#include "Rendering/RenderResources.h"
#include "Resource/FontFaceCache.h"
#include "Text/JsonDocument.h"
#include "Text/StringTable.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <utility>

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
        if (!CanBindTextures(textures))
        {
            LOG_WARNING("文字スタイルには別のテクスチャ登録先が設定されています。登録先を変えるには先に Shutdown を呼んでください");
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

        Container::VariableArray<UiFontBakeInput> inputs;
        if (!CollectBakeInputs(strings, uiScale, true, inputs))
        {
            return false;
        }
        Container::VariableArray<UiFontBakeResult> results;
        BakeCpu(inputs, reader, results);
        m_Textures = &textures;
        const uint64_t textureClearSerial = textures.GetTextureClearSerial();
        bool bAnyUploaded = false;
        for (size_t i = 0; i < results.size(); ++i)
        {
            auto& result = results[i];
            if (!result.bSucceeded)
            {
                continue;
            }
            if (!result.Atlas->Upload(textures))
            {
                LOG_WARNING("文字スタイルを構築できません。style=%s px=%u", result.Style.c_str(), result.EffectivePx);
                continue;
            }
            bAnyUploaded = true;
            LOG_INFO("文字スタイルを構築しました。style=%s px=%u atlas=%ux%u glyphs=%zu",
                     result.Style.c_str(), result.EffectivePx, result.Atlas->GetWidth(), result.Atlas->GetHeight(),
                     CountBakedGlyphs(*result.Atlas, inputs[i].Desc));
        }
        if (!bAnyUploaded)
        {
            return false;
        }
        Container::VariableArray<UiRetiredFont> retired;
        ReplaceBakedStyles(std::move(results), uiScale, textureClearSerial, retired);
        return true;
#endif
    }

    bool UiTextStyles::CanBindTextures(const Rendering::TextureResources& textures) const
    {
        return !m_Textures || m_Textures == &textures;
    }

    bool UiTextStyles::BindTextures(const Rendering::TextureResources& textures)
    {
        if (!CanBindTextures(textures))
        {
            return false;
        }
        if (!m_Textures)
        {
            m_Textures = &textures;
        }
        return true;
    }

    bool UiTextStyles::CollectBakeInputs(const StringTable& strings, float uiScale, bool bAllStyles,
                                         Container::VariableArray<UiFontBakeInput>& out) const
    {
        out.clear();
        if (!std::isfinite(uiScale))
        {
            return false;
        }
        out.reserve(m_Definitions.size());
        for (const auto& definition : m_Definitions)
        {
            const uint32_t px = ComputeEffectivePx(definition.BasePx, uiScale);
            if (!bAllStyles && GetEffectivePx(definition.Name) == px)
            {
                continue;
            }
            auto& input = out.emplace_back();
            input.Style = definition.Name;
            input.Desc.Faces = definition.Faces;
            input.Desc.PixelHeight = px;
            input.Desc.AtlasWidth = 0;
            Container::VariableArray<uint32_t> collected;
            for (const auto& prefix : definition.CharsetPrefixes)
            {
                strings.CollectCodepoints(collected, prefix);
                // 接頭辞間で重複した文字の整列・一意化は FontAtlas に任せる。
                auto& codepoints = input.Desc.Codepoints;
                codepoints.insert(codepoints.end(), collected.begin(), collected.end());
            }
        }
        return true;
    }

    void UiTextStyles::BakeCpu(const Container::VariableArray<UiFontBakeInput>& inputs, const Asset::AssetFileReader& reader,
                               Container::VariableArray<UiFontBakeResult>& out)
    {
        out.clear();
        out.reserve(inputs.size());
        FontFaceCache faceCache;
        for (const auto& input : inputs)
        {
            auto& result = out.emplace_back();
            result.Style = input.Style;
            result.EffectivePx = input.Desc.PixelHeight;
            result.Atlas = Container::MakeShared<FontAtlas>();
            result.Metrics = Container::MakeUnique<FontAtlasTextMetrics>();
            result.bSucceeded = result.Atlas->BuildCpu(input.Desc, reader, &faceCache) &&
                                result.Metrics->Bind(result.Atlas, input.Desc, reader, &faceCache);
            if (!result.bSucceeded)
            {
                LOG_WARNING("文字スタイルを構築できません。style=%s px=%u", result.Style.c_str(), result.EffectivePx);
            }
        }
    }

    Rendering::TextureCreateInfo UiTextStyles::MakeAtlasTextureCreateInfo(const FontAtlas& atlas)
    {
        Rendering::TextureCreateInfo info;
        info.Width = atlas.GetWidth();
        info.Height = atlas.GetHeight();
        info.PixelFormat = Rendering::TextureCreateInfo::Format::RGBA8_UNORM;
        info.DebugName = "CoreText.FontAtlas";
        return info;
    }

    void UiTextStyles::ReplaceBakedStyles(Container::VariableArray<UiFontBakeResult>&& results, float uiScale,
                                          uint64_t textureClearSerial, Container::VariableArray<UiRetiredFont>& outRetired)
    {
        // 焼き直しを省いたスタイルも、同じ実効画素数なら新しい倍率で等倍表示する。
        for (const auto& definition : m_Definitions)
        {
            auto* style = FindBakedStyle(definition.Name);
            if (style && style->EffectivePx == ComputeEffectivePx(definition.BasePx, uiScale) &&
                std::none_of(results.begin(), results.end(), [&](const UiFontBakeResult& result) { return result.Style == definition.Name; }))
            {
                style->BakedUiScale = uiScale;
            }
        }
        for (auto& result : results)
        {
            if (!result.bSucceeded || !result.Atlas || !result.Atlas->IsValid())
            {
                continue;
            }
            auto* style = FindBakedStyle(result.Style);
            if (style)
            {
                outRetired.push_back({std::move(style->Atlas)});
                style->Cache.Clear();
                style->Metrics->Unbind();
            }
            else
            {
                auto& added = m_BakedStyles.emplace_back(Container::MakeUnique<BakedStyle>());
                added->Name = std::move(result.Style);
                style = added.get();
            }
            style->EffectivePx = result.EffectivePx;
            style->Atlas = std::move(result.Atlas);
            style->TextureClearSerial = textureClearSerial;
            style->Metrics = std::move(result.Metrics);
            style->BakedUiScale = uiScale;
        }
        m_BakedUiScale = uiScale;
    }

    void UiTextStyles::Shutdown(Rendering::TextureResources& textures)
    {
        for (auto& style : m_BakedStyles)
        {
            style->Cache.Clear();
            style->Metrics->Unbind();
            style->Atlas->Shutdown(textures);
        }
        m_BakedStyles.clear();
        m_Textures = nullptr;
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

    bool UiTextStyles::IsTextureCurrent(const BakedStyle& style) const
    {
        return !m_Textures || m_Textures->GetTextureClearSerial() == style.TextureClearSerial;
    }

    const FontAtlas* UiTextStyles::GetAtlas(Container::AnsiStringView style) const
    {
        const auto* baked = FindBakedStyle(style);
        return baked && IsTextureCurrent(*baked) ? baked->Atlas.get() : nullptr;
    }

    Rendering::TextureHandle UiTextStyles::GetTextureHandle(Container::AnsiStringView style) const
    {
        const auto* atlas = GetAtlas(style);
        return atlas ? atlas->GetTextureHandle() : Rendering::TextureHandle::Invalid();
    }

    bool UiTextStyles::TryGetTextureClearSerial(Container::AnsiStringView style, uint64_t& outSerial) const
    {
        const auto* baked = FindBakedStyle(style);
        if (!baked)
        {
            return false;
        }
        outSerial = baked->TextureClearSerial;
        return true;
    }

    bool UiTextStyles::TryGetCurrentTextureClearSerial(uint64_t& outSerial) const
    {
        if (!m_Textures)
        {
            return false;
        }
        outSerial = m_Textures->GetTextureClearSerial();
        return true;
    }

    const ITextMetrics* UiTextStyles::GetMetrics(Container::AnsiStringView style) const
    {
        const auto* baked = FindBakedStyle(style);
        return baked ? baked->Metrics.get() : nullptr;
    }

    float UiTextStyles::GetBakedUiScale(Container::AnsiStringView style) const
    {
        const auto* baked = FindBakedStyle(style);
        return baked ? baked->BakedUiScale : 0.0f;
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
        return baked ? &baked->Cache.GetOrLayout(utf8, *baked->Metrics, settings) : nullptr;
    }
}

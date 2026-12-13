// UI の資源を初期化し、実時間で更新した UI を Canvas の一時の板へ渡す。
#include "UI/UiSystem.h"

#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Text/StringTable.h"
#include "Thread/JobSystem.h"
#if NORVES_ENABLE_LOGGING
#include "Asset/AssetFileReader.h"
#include "Container/UnorderedSet.h"
#include "Text/JsonDocument.h"
#endif

namespace NorvesLib::Core::UI
{
#if NORVES_ENABLE_LOGGING
    namespace
    {
        void LogBakedStyleCount(const Asset::AssetFileReader& reader, const UiTextStyles& textStyles)
        {
            // 定義の件数には構築失敗分も含まれるため、登録された atlas だけを数える。
            const auto file = reader.Read(UiTextStyles::kDefaultJsonPath);
            JsonDocument document;
            if (!file.Succeeded() || !JsonDocument::TryParseUtf8(file.Blob.GetSpan(), document))
            {
                LOG_WARNING("文字スタイルの定義表を再取得できず、構築件数を集計できませんでした");
                return;
            }

            const auto styles = document.GetRoot().FindMember("styles");
            Container::UnorderedSet<const FontAtlas*> atlases;
            for (size_t i = 0; i < styles.GetObjectSize(); ++i)
            {
                if (const auto* atlas = textStyles.GetAtlas(styles.GetMemberName(i)))
                {
                    atlases.insert(atlas);
                }
            }
            LOG_INFO("UI の文字スタイルを構築しました。styles=%zu uiScale=%g", atlases.size(), textStyles.GetBakedUiScale());
        }
    }
#endif

    bool UiSystem::Initialize(const UiSystemInitDesc& desc)
    {
        if (!desc.Textures)
        {
            LOG_WARNING("UI のテクスチャの登録先がありません");
            return false;
        }
        if (m_bInitialized)
        {
            Shutdown(*desc.Textures);
        }

        m_ScaleModel.SetViewport(desc.ViewportWidth, desc.ViewportHeight);
        m_DrawList.SetViewportHeight(static_cast<float>(m_ScaleModel.GetViewportHeight()));
        SetUserScale(desc.UserScale);
        const float uiScale = m_ScaleModel.GetUiScale();
        LOG_INFO("UI の倍率を設定しました。uiScale=%g", uiScale);

        if (!desc.Reader)
        {
            LOG_WARNING("UI 資源の読み込み元がありません");
            return false;
        }

        StringTable* strings = desc.Strings;
        if (strings && strings->GetActiveLanguage().empty())
        {
            if (!strings->LoadLanguage(desc.DefaultLanguage, *desc.Reader) ||
                !strings->SetActiveLanguage(desc.DefaultLanguage))
            {
                strings = nullptr;
            }
        }
        if (strings)
        {
            const auto language = strings->GetActiveLanguage();
            LOG_INFO("UI の文字列表を選択しました。language=%.*s", static_cast<int>(language.size()), language.data());
        }
        else
        {
            LOG_WARNING("UI の文字列表が利用できないため、基本文字だけで文字の atlas を構築します");
        }

        const bool atlasReady = m_Atlas.Load(*desc.Reader, *desc.Textures);
        if (atlasReady)
        {
            LOG_INFO("UI の画像 atlas を読み込みました");
        }
        else
        {
            LOG_WARNING("UI の画像 atlas を読み込めませんでした");
        }

        const StringTable basicCharacters;
        if (m_TextStyles.Build(*desc.Reader, *desc.Textures, strings ? *strings : basicCharacters, uiScale))
        {
#if NORVES_ENABLE_LOGGING
            LogBakedStyleCount(*desc.Reader, m_TextStyles);
#endif
        }
        else
        {
            LOG_WARNING("UI の文字スタイルを構築できませんでした。styles=0");
        }

        auto* renderWorld = desc.RenderWorld;
        if (!renderWorld && Engine::GEngine)
        {
            renderWorld = &Engine::GEngine->GetRenderWorld();
        }
        if (renderWorld && &renderWorld->GetRenderResources().Textures() != desc.Textures)
        {
            LOG_WARNING("UI のテクスチャの登録先が描画先と違うため、文字の焼き直しを無効にします");
            renderWorld = nullptr;
        }
        const UiFontServiceDesc fontServiceDesc{
            .Reader = *desc.Reader,
            .RenderWorld = renderWorld,
            .Strings = desc.Strings,
            .Jobs = desc.Jobs ? desc.Jobs : &Thread::JobSystem::Get(),
            .DebounceSeconds = desc.FontRebuildDebounceSeconds};
        const float bakedUiScale = m_TextStyles.GetBakedUiScale();
        m_FontService.Bind(fontServiceDesc, m_TextStyles, bakedUiScale > 0.0f ? bakedUiScale : uiScale);

        if (m_HudChannels.LoadPolicy(*desc.Reader))
        {
            LOG_INFO("HUD の表示方針を初期化しました");
        }
        else
        {
            LOG_WARNING("HUD の表示方針を読み込めませんでした");
        }

        m_bInitialized = true;
        return atlasReady;
    }

    void UiSystem::Shutdown(Rendering::TextureResources& textures)
    {
        m_DrawList.Reset();
        m_Fade = UiFade{};
        m_HudChannels.Clear();
        m_FontService.Shutdown();
        m_TextStyles.Shutdown(textures);
        m_Atlas.Shutdown(textures);
        m_bInitialized = false;
    }

    void UiSystem::Tick(float realDeltaSeconds, uint32_t viewportWidth, uint32_t viewportHeight)
    {
        if (viewportWidth != m_ScaleModel.GetViewportWidth() || viewportHeight != m_ScaleModel.GetViewportHeight())
        {
            m_ScaleModel.SetViewport(viewportWidth, viewportHeight);
        }
        m_DrawList.SetViewportHeight(static_cast<float>(m_ScaleModel.GetViewportHeight()));
        if (m_bInitialized)
        {
            m_FontService.Tick(realDeltaSeconds, m_ScaleModel.GetUiScale());
        }
        m_Fade.Tick(realDeltaSeconds);
        m_HudChannels.Tick(realDeltaSeconds);
    }

    void UiSystem::AppendBoardProxies(Container::VariableArray<Rendering::BoardProxy>& outProxies)
    {
        if (m_bInitialized)
        {
            uint64_t serial;
            if (m_TextStyles.TryGetCurrentTextureClearSerial(serial))
            {
                m_DrawList.AppendTo(outProxies, serial);
            }
            else
            {
                m_DrawList.AppendTo(outProxies);
            }
            if (m_Fade.IsVisible())
            {
                // ゲームが積んだクリップやグループの不透明度を全画面フェードに適用しない。
                UiDrawList fadeList;
                fadeList.SetViewportHeight(static_cast<float>(m_ScaleModel.GetViewportHeight()));
                fadeList.SetLayer(UiLayer::Fade);
                DrawPanel({fadeList, m_ScaleModel, m_Atlas}, m_ScaleModel.GetViewportRect(), m_Fade.GetBoardTintLinear());
                fadeList.AppendTo(outProxies);
            }
        }
        m_DrawList.Reset();
    }
}

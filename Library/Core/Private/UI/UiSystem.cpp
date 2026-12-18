// UI の資源を初期化し、実時間で更新した UI を Canvas の一時の板へ渡す。
#include "UI/UiSystem.h"

#include "Engine/Engine.h"
#include "Input/InputBindingNames.h"
#include "Input/InputMapper.h"
#include "Input/InputSystem.h"
#include "Logging/LogMacros.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Text/StringTable.h"
#include "Thread/JobSystem.h"
#include "UI/IUiHost.h"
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

    UiSystem::~UiSystem()
    {
        DetachInputGlyphs();
    }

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

        m_Strings = desc.Strings;
        if (!m_GlyphSet.Load(*desc.Reader, *desc.Textures))
        {
            LOG_WARNING("入力グリフを読み込めなかったため、操作の案内を文字で表示します");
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
        m_Interaction.Reset();
        m_RehoverFramesAfterScroll = 0;
        m_bRefocusAfterScroll = false;
        m_Fade = UiFade{};
        m_HudChannels.Clear();
        m_FontService.Shutdown();
        m_TextStyles.Shutdown(textures);
        DetachInputGlyphs();
        m_GlyphSet.Shutdown(textures);
        m_Strings = nullptr;
        m_Atlas.Shutdown(textures);
        m_bInitialized = false;
    }

    void UiSystem::AttachServices(Input::InputRouter& router, Engine::SimulationPauseState& pauseState)
    {
        m_InputController.Attach(router, Input::InputRouter::PriorityUI);
        m_Screens.BindPauseState(&pauseState);
    }

    void UiSystem::DetachServices()
    {
        DetachInputGlyphs();
        m_InputController.Detach();
        m_Screens.BindPauseState(nullptr);
    }

    void UiSystem::AttachInputGlyphs(Input::InputSystem& input, const Input::InputMapper& mapper,
                                     const Input::InputBindingSet* bindings)
    {
        DetachInputGlyphs();
        m_GlyphInput = &input;
        m_GlyphMapper = &mapper;
        m_GlyphContext = mapper.GetActiveContext();
        m_ActiveDevice = input.GetActiveDeviceKind();
        m_GlyphResolver.Bind(bindings, &m_GlyphSet);
        input.OnActiveDeviceKindChanged().Add(this, &UiSystem::OnActiveDeviceKindChanged);
        m_GlyphResolver.OnBindingsChanged().Add(this, &UiSystem::OnBindingsChanged);
        ++m_InlineIconGeneration;
    }

    void UiSystem::DetachInputGlyphs()
    {
        if (!m_GlyphInput)
        {
            return;
        }
        m_GlyphInput->OnActiveDeviceKindChanged().Remove(this, &UiSystem::OnActiveDeviceKindChanged);
        m_GlyphResolver.OnBindingsChanged().Remove(this, &UiSystem::OnBindingsChanged);
        m_GlyphInput = nullptr;
        m_GlyphMapper = nullptr;
        m_GlyphContext = {};
        m_GlyphResolver.Bind(nullptr, nullptr);
        ++m_InlineIconGeneration;
    }

    void UiSystem::OnActiveDeviceKindChanged(Input::EInputDeviceKind kind)
    {
        m_ActiveDevice = kind;
        ++m_InlineIconGeneration;
    }

    void UiSystem::OnBindingsChanged()
    {
        ++m_InlineIconGeneration;
    }

#if NORVES_BUILD_DEVELOPMENT
    void UiSystem::SetForcedInputDevice(Input::EInputDeviceKind kind)
    {
        if (!m_bForceInputDevice || m_ForcedDevice != kind)
        {
            m_ForcedDevice = kind;
            m_bForceInputDevice = true;
            ++m_InlineIconGeneration;
        }
    }

    void UiSystem::ClearForcedInputDevice()
    {
        if (m_bForceInputDevice)
        {
            m_bForceInputDevice = false;
            ++m_InlineIconGeneration;
        }
    }
#endif

    Input::EInputDeviceKind UiSystem::GetInlineIconDevice() const
    {
#if NORVES_BUILD_DEVELOPMENT
        if (m_bForceInputDevice)
        {
            return m_ForcedDevice;
        }
#endif
        return m_ActiveDevice;
    }

    bool UiSystem::ResolveInlineIcon(Container::AnsiStringView action, UiInlineIcon& out) const
    {
        if (!m_GlyphMapper)
        {
            return false;
        }
        const size_t dot = action.rfind('.');
        const Identity context = dot == Container::AnsiStringView::npos
            ? m_GlyphMapper->GetActiveContext() : Identity(action.substr(0, dot));
        if (dot != Container::AnsiStringView::npos)
        {
            action.remove_prefix(dot + 1);
        }
        if (!context.IsValid() || action.empty())
        {
            return false;
        }

        out = {};
        const auto resolved = m_GlyphResolver.Resolve(context, Identity(action), GetInlineIconDevice());
        if (resolved.Glyph && m_GlyphSet.IsValid())
        {
            out.Texture = m_GlyphSet.GetTexture();
            out.UVRect = resolved.Glyph->UVRect;
            return true;
        }

        // エンジン内の String は UTF-8。文字列表とグリフ表のどちらも同じビューで扱える。
        Container::AnsiStringView label;
        if (!resolved.bAssigned)
        {
            label = m_Strings ? m_Strings->Get(resolved.LabelKey) : Container::StringView(m_GlyphSet.GetUnassignedLabel());
        }
        else if (resolved.Glyph)
        {
            label = resolved.Glyph->Label;
        }
        else if (const char* name = Input::GetInputCodeName(resolved.Source.Kind, resolved.Source.Code))
        {
            label = name;
        }
        else if (!resolved.GlyphId.empty())
        {
            label = resolved.GlyphId;
        }
        else
        {
            label = m_Strings ? m_Strings->Get("input.unknown"_id) : "?";
        }
        // 代替文字に含まれる記法を新しいアイコンとして組まない。
        out.FallbackText = label.find(TextLayout::IconPrefix) == Container::AnsiStringView::npos ? label : "?";
        return true;
    }

    const UiFocusable* UiSystem::GetOperableFocus() const
    {
        const auto* item = UiFocusNavigator::Find(m_Interaction.GetCompletedFocusables(), m_Interaction.GetFocus());
        return item && item->bEnabled && item->Scope >= m_Interaction.GetInputScopeFloor() ? item : nullptr;
    }

    void UiSystem::ApplyAction(UiAction action, Input::InputAction phase)
    {
        if (phase == Input::InputAction::Released)
        {
            return;
        }

        const auto items = m_Interaction.GetCompletedFocusables();
        const auto focus = m_Interaction.GetFocus();
        const auto floor = m_Interaction.GetInputScopeFloor();
        UiWidgetId next = kInvalidUiWidgetId;
        UiNavDirection direction;
        if (TryGetNavDirection(action, direction))
        {
            if (direction == UiNavDirection::Left || direction == UiNavDirection::Right)
            {
                const auto* item = GetOperableFocus();
                if (item && item->bCapturesHorizontal)
                {
                    m_Interaction.AddValueSteps(focus, direction == UiNavDirection::Left ? -1 : 1);
                    return;
                }
            }
            m_bRefocusAfterScroll = false;
            next = UiFocusNavigator::FindInDirection(items, focus, direction, floor, m_NavSettings);
        }
        else if (action == UiAction::FocusNext || action == UiAction::FocusPrev)
        {
            m_bRefocusAfterScroll = false;
            next = UiFocusNavigator::FindNextInOrder(items, focus, action == UiAction::FocusPrev, floor);
        }
        else if (phase == Input::InputAction::Pressed)
        {
            switch (action)
            {
            case UiAction::Confirm:
                if (GetOperableFocus())
                {
                    m_Interaction.Activate(focus);
                    return;
                }
                [[fallthrough]];
            case UiAction::Cancel:
            case UiAction::TabPrev:
            case UiAction::TabNext:
                m_Screens.DispatchAction(action);
                return;
            default:
                return;
            }
        }
        if (next != kInvalidUiWidgetId)
        {
            m_Interaction.SetFocus(next, false);
        }
    }

    void UiSystem::ApplyInputEvent(const UiInputEvent& event)
    {
        if (event.Type == UiInputEventType::Action)
        {
            ApplyAction(event.Action, event.Phase);
            return;
        }
        m_Interaction.SetPointerPosition(event.X, event.Y);
        if (event.Type == UiInputEventType::Scroll)
        {
            if (m_Interaction.AddScroll(event.ScrollDelta, event.X, event.Y))
            {
                // ScrollList は部品を登録した後にオフセットを更新する。
                // 新しい配置が登録される次のフレームまで、ポインタの下の部品を判定し直す。
                m_RehoverFramesAfterScroll = 2;
                m_bRefocusAfterScroll = true;
            }
            return;
        }

        if (event.Type == UiInputEventType::PointerMove &&
            !m_InputController.IsModalOpen() && !m_InputController.IsPointerActive())
        {
            m_Interaction.SetHovered(kInvalidUiWidgetId);
            return;
        }

        const auto hit = UiFocusNavigator::HitTest(m_Interaction.GetCompletedFocusables(), event.X, event.Y,
                                                   m_Interaction.GetInputScopeFloor(), false);
        switch (event.Type)
        {
        case UiInputEventType::PointerMove:
            m_Interaction.SetHovered(hit);
            if (!m_Interaction.IsPointerDown() && hit != kInvalidUiWidgetId && hit != m_Interaction.GetFocus())
            {
                m_Interaction.SetFocus(hit, true);
            }
            break;
        case UiInputEventType::PointerDown:
            m_Interaction.SetPointerDown(true, hit);
            m_Interaction.SetHovered(hit);
            if (hit != kInvalidUiWidgetId)
            {
                m_Interaction.SetFocus(hit, true);
            }
            else if (event.Action == UiAction::Confirm)
            {
                // 部品の外での決定は、フォーカス中の部品を操作せず画面へ送る。
                m_Screens.DispatchAction(UiAction::Confirm);
            }
            else if (event.Action != UiAction::None)
            {
                ApplyAction(event.Action, Input::InputAction::Pressed);
            }
            break;
        case UiInputEventType::PointerUp:
            if (hit != kInvalidUiWidgetId && hit == m_Interaction.GetPressedId())
            {
                m_Interaction.Activate(hit);
            }
            m_Interaction.SetPointerDown(false, kInvalidUiWidgetId);
            m_Interaction.SetHovered(hit);
            if (hit != kInvalidUiWidgetId && hit != m_Interaction.GetFocus())
            {
                m_Interaction.SetFocus(hit, true);
            }
            break;
        default:
            break;
        }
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
        m_Interaction.BeginInputFrame();
        m_InputEvents.clear();
        m_InputController.Drain(realDeltaSeconds, m_InputEvents);
        for (const auto& event : m_InputEvents)
        {
            ApplyInputEvent(event);
        }

        m_Screens.ApplyPending();
        m_Interaction.SetInputScopeFloor(m_Screens.GetInputScopeFloor());
        m_InputController.SetModalOpen(m_Screens.IsModalOpen());
        m_InputController.SetPointerActive(m_Screens.IsCursorRequested());

        // OnTick 内の RemoveNow で添字が詰まっても次の画面を飛ばさないよう、更新前に画面、スコープ、入力を受けるかどうかを写す。
        m_TickScreens.clear();
        for (size_t i = 0; i < m_Screens.GetCount(); ++i)
        {
            m_TickScreens.push_back({&m_Screens.GetAt(i), m_Screens.GetScopeAt(i), m_Screens.AcceptsInputAt(i)});
        }

        if (m_GlyphMapper)
        {
            const Identity context = m_GlyphMapper->GetActiveContext();
            if (m_GlyphContext != context)
            {
                m_GlyphContext = context;
                ++m_InlineIconGeneration;
            }
        }
        const UiWidgetContext widgets = MakeWidgetContext();
        for (const auto& entry : m_TickScreens)
        {
            UiScreen* screen = entry.Screen;
            if (!m_Screens.Contains(*screen))
            {
                continue;
            }
            m_Interaction.SetScope(entry.Scope);
            m_Interaction.SetScopeAcceptsInput(entry.bAcceptsInput);
            screen->OnTick({widgets, m_Interaction, realDeltaSeconds, m_Screens.GetTop() == screen});
        }
        m_Interaction.SetScope(0);
        m_Interaction.SetScopeAcceptsInput(true);

        m_Fade.Tick(realDeltaSeconds);
        m_HudChannels.Tick(realDeltaSeconds);
        if (m_bInitialized)
        {
            if (auto* host = m_Screens.GetHost())
            {
                const auto previousLayer = m_DrawList.GetLayer();
                m_DrawList.SetLayer(UiLayer::Hud);
                host->OnDrawHud(*this);
                m_DrawList.SetLayer(previousLayer);
            }
        }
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

        m_Interaction.EndFrame();
        const auto items = m_Interaction.GetCompletedFocusables();
        const auto floor = m_Interaction.GetInputScopeFloor();
        m_WidgetHitRects.clear();
        m_ScrollViewRects.clear();
        for (const auto& item : items)
        {
            if (item.bEnabled && item.Scope >= floor)
            {
                const UiRect rect = item.GetHitRect();
                if (!rect.IsEmpty())
                {
                    m_WidgetHitRects.push_back(rect);
                }
            }
        }
        for (const auto& target : m_Interaction.GetCompletedScrollTargets())
        {
            if (target.Scope >= floor && !target.ViewRectPx.IsEmpty())
            {
                m_ScrollViewRects.push_back(target.ViewRectPx);
            }
        }
        m_InputController.SetInteractiveRects(m_WidgetHitRects, m_ScrollViewRects);
        const bool modalOpen = m_Screens.IsModalOpen();
        m_InputController.SetModalOpen(modalOpen);
        m_InputController.SetPointerActive(m_Screens.IsCursorRequested());
        if (m_RehoverFramesAfterScroll > 0)
        {
            --m_RehoverFramesAfterScroll;
            if ((modalOpen || m_InputController.IsPointerActive()) && !m_Interaction.IsPointerDown())
            {
                const auto hit = UiFocusNavigator::HitTest(items, m_Interaction.GetPointerX(), m_Interaction.GetPointerY(),
                                                           floor, false);
                m_Interaction.SetHovered(hit);
                if (m_bRefocusAfterScroll && hit != kInvalidUiWidgetId && hit != m_Interaction.GetFocus())
                {
                    m_Interaction.SetFocus(hit, true);
                }
            }
            if (m_RehoverFramesAfterScroll == 0)
            {
                m_bRefocusAfterScroll = false;
            }
        }
        if (modalOpen && !GetOperableFocus())
        {
            m_Interaction.SetFocus(UiFocusNavigator::FindFirstEnabled(items, floor), false);
        }
        m_DrawList.Reset();
    }
}

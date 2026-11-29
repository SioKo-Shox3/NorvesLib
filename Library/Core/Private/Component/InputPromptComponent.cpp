// 入力装置の切り替えを購読し、割当に対応するグリフと UTF-8 のラベルを更新する。
#include "Component/InputPromptComponent.h"
#include "Component/TextComponent.h"
#include "Input/InputBindingNames.h"
#include "Input/InputSystem.h"
#include "Text/StringTable.h"

namespace NorvesLib::Core::Component
{
    IMPLEMENT_CLASS(InputPromptComponent, BoardComponent)

    InputPromptComponent::InputPromptComponent() = default;

    InputPromptComponent::InputPromptComponent(const FieldInitializer* initializer)
        : BoardComponent(initializer)
    {
    }

    InputPromptComponent::InputPromptComponent(const IUnknown* sourceObject)
        : BoardComponent(sourceObject)
    {
    }

    InputPromptComponent::~InputPromptComponent()
    {
        UnsubscribeInput();
    }

    void InputPromptComponent::Finalize()
    {
        // 破棄の途中でほかのコンポーネントや World に触れないよう、表示を更新せずに参照を解放する。
        UnsubscribeInput();
        m_Resolver = nullptr;
        m_Glyphs = nullptr;
        m_StringTable = nullptr;
        m_Label.reset();
        m_CurrentGlyph = {};
        BoardComponent::Finalize();
    }

    void InputPromptComponent::UnsubscribeInput()
    {
        if (m_Input)
        {
            m_Input->OnActiveDeviceKindChanged().Remove(this, &InputPromptComponent::OnActiveDeviceKindChanged);
            m_Input = nullptr;
        }
    }

    void InputPromptComponent::BindInput(Input::InputSystem* input, const Input::InputGlyphResolver* resolver,
                                         const Input::InputGlyphSet* glyphs)
    {
        UnsubscribeInput();
        m_Input = input;
        m_Resolver = input ? resolver : nullptr;
        m_Glyphs = input ? glyphs : nullptr;
        if (m_Input)
        {
            m_Input->OnActiveDeviceKindChanged().Add(this, &InputPromptComponent::OnActiveDeviceKindChanged);
            m_DeviceKind = m_Input->GetActiveDeviceKind();
        }
        RefreshPrompt();
    }

    void InputPromptComponent::OnActiveDeviceKindChanged(Input::EInputDeviceKind kind)
    {
        m_DeviceKind = kind;
        RefreshPrompt();
    }

    void InputPromptComponent::SetAction(Identity context, Identity action)
    {
        m_Context = context;
        m_Action = action;
        RefreshPrompt();
    }

    void InputPromptComponent::SetLabelComponent(const Container::TSharedPtr<TextComponent>& label)
    {
        m_Label = label;
        RefreshPrompt();
    }

    void InputPromptComponent::SetStringTable(const StringTable* table)
    {
        m_StringTable = table;
        RefreshPrompt();
    }

    Container::StringView InputPromptComponent::GetLabelText() const
    {
        if (!m_Input)
        {
            return {};
        }
        if (m_CurrentGlyph.Glyph)
        {
            return m_CurrentGlyph.Glyph->Label;
        }
        if (m_CurrentGlyph.bAssigned)
        {
            const auto& source = m_CurrentGlyph.Source;
            const char* name = Input::GetInputCodeName(source.Kind, source.Code);
            return name ? Container::StringView(name) : Container::StringView(m_CurrentGlyph.GlyphId);
        }
        if (m_StringTable)
        {
            const auto translation = m_StringTable->Get(Input::kInputUnassignedLabelKey);
            // 未翻訳なら Get はキー自身のビューを返す。同じ綴りの訳も区別する。
            if (translation.data() != Input::kInputUnassignedLabelKey.GetView().data())
            {
                return translation;
            }
        }
        return m_Glyphs ? Container::StringView(m_Glyphs->GetUnassignedLabel()) : Container::StringView{};
    }

    void InputPromptComponent::RefreshPrompt()
    {
        const bool hadGlyph = m_CurrentGlyph.Glyph != nullptr;
        m_CurrentGlyph = m_Resolver && m_Glyphs ? m_Resolver->Resolve(m_Context, m_Action, m_DeviceKind)
                                               : Input::InputGlyphRef{};
        const auto* glyph = m_CurrentGlyph.Glyph;
        if (glyph)
        {
            const auto texture = m_Glyphs->GetTexture();
            if (texture != GetTextureHandle())
            {
                SetTextureHandle(texture);
            }
            if (glyph->UVRect != GetUVRect())
            {
                SetUVRect(glyph->UVRect);
            }
            if (GetSizePx() == Math::Vector2(0.0f, 0.0f))
            {
                SetSizePx(Math::Vector2(static_cast<float>(m_Glyphs->GetCellWidth()),
                                        static_cast<float>(m_Glyphs->GetCellHeight())));
            }
        }
        if (hadGlyph != (glyph != nullptr))
        {
            MarkRenderStateDirty();
        }
        if (const auto label = m_Label.lock())
        {
            const auto text = GetLabelText();
            if (text != Container::StringView(label->GetText()))
            {
                label->SetText(Container::String(text));
            }
        }
    }

    bool InputPromptComponent::BuildBoardProxy(Rendering::BoardProxy& outProxy,
                                              const Rendering::MaterialResources* materials) const
    {
        return m_CurrentGlyph.Glyph && BoardComponent::BuildBoardProxy(outProxy, materials);
    }
}

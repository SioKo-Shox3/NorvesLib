// 入力装置と割当の変更を購読し、割当に対応するグリフと UTF-8 のラベルを更新する。
#include "Component/InputPromptComponent.h"
#include "Component/TextComponent.h"
#include "Input/InputBindingNames.h"
#include "Input/InputSystem.h"
#include "Object/World.h"
#include "Text/StringTable.h"

namespace NorvesLib::Core::Component
{
    namespace
    {
        TextComponent* FindLabelInEntity(const Entity* entity, uint64_t componentId)
        {
            if (!entity || entity->IsPendingDestroy())
            {
                return nullptr;
            }

            for (auto* inner : entity->GetInners())
            {
                auto* label = CastTo<TextComponent>(inner);
                if (label && label->GetComponentId() == componentId)
                {
                    return label;
                }
            }
            return nullptr;
        }

        TextComponent* FindLabelInSubtree(const Entity* entity, uint64_t componentId)
        {
            if (!entity || entity->IsPendingDestroy())
            {
                return nullptr;
            }

            if (auto* label = FindLabelInEntity(entity, componentId))
            {
                return label;
            }
            for (const auto* child : entity->GetChildEntities())
            {
                if (auto* label = FindLabelInSubtree(child, componentId))
                {
                    return label;
                }
            }
            return nullptr;
        }
    }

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
        m_StringTable = nullptr;
        m_LabelEntity = {};
        m_LabelObjectId = 0;
        m_LabelComponentId = 0;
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
        if (m_Resolver)
        {
            m_Resolver->OnBindingsChanged().Remove(this, &InputPromptComponent::OnBindingsChanged);
            m_Resolver = nullptr;
        }
    }

    void InputPromptComponent::BindInput(Input::InputSystem* input, Input::InputGlyphResolver* resolver)
    {
        UnsubscribeInput();
        m_Input = input;
        m_Resolver = input ? resolver : nullptr;
        if (m_Input)
        {
            m_Input->OnActiveDeviceKindChanged().Add(this, &InputPromptComponent::OnActiveDeviceKindChanged);
            m_DeviceKind = m_Input->GetActiveDeviceKind();
        }
        if (m_Resolver)
        {
            m_Resolver->OnBindingsChanged().Add(this, &InputPromptComponent::OnBindingsChanged);
        }
        RefreshPrompt();
    }

    void InputPromptComponent::OnActiveDeviceKindChanged(Input::EInputDeviceKind kind)
    {
        m_DeviceKind = kind;
        RefreshPrompt();
    }

    void InputPromptComponent::OnBindingsChanged()
    {
        RefreshPrompt();
    }

    void InputPromptComponent::SetAction(Identity context, Identity action)
    {
        m_Context = context;
        m_Action = action;
        RefreshPrompt();
    }

    void InputPromptComponent::SetLabelComponent(TextComponent* label)
    {
        const auto* owner = label ? label->GetOwner() : nullptr;
        m_LabelEntity = owner ? owner->GetEntityHandle() : EntityHandle{};
        m_LabelObjectId = owner ? owner->GetObjectId() : 0;
        m_LabelComponentId = owner ? label->GetComponentId() : 0;
        RefreshPrompt();
    }

    TextComponent* InputPromptComponent::FindLabelComponent()
    {
        if (m_LabelComponentId == 0)
        {
            return nullptr;
        }

        const auto* owner = GetOwner();
        const auto* world = owner ? owner->GetWorld() : nullptr;
        if (!world)
        {
            return nullptr;
        }

        if (m_LabelEntity.IsValid())
        {
            return FindLabelInEntity(world->ResolveEntityHandle(m_LabelEntity), m_LabelComponentId);
        }

        TextComponent* label = nullptr;
        if (m_LabelObjectId != 0)
        {
            label = FindLabelInEntity(world->FindEntityByObjectId(m_LabelObjectId), m_LabelComponentId);
        }
        if (!label)
        {
            // Initialize の時点では木に接続済みでも、行や ObjectId がまだ割り当てられていないことがある。
            for (const auto* root : world->GetRootEntities())
            {
                label = FindLabelInSubtree(root, m_LabelComponentId);
                if (label)
                {
                    break;
                }
            }
        }

        if (label)
        {
            const auto* labelOwner = label->GetOwner();
            const auto handle = labelOwner->GetEntityHandle();
            if (handle.IsValid())
            {
                m_LabelEntity = handle;
            }
            m_LabelObjectId = labelOwner->GetObjectId();
        }
        return label;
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
        const auto* glyphs = m_Resolver ? m_Resolver->GetGlyphSet() : nullptr;
        return glyphs ? Container::StringView(glyphs->GetUnassignedLabel()) : Container::StringView{};
    }

    void InputPromptComponent::RefreshPrompt()
    {
        const bool hadGlyph = m_CurrentGlyph.Glyph != nullptr;
        m_CurrentGlyph = m_Resolver ? m_Resolver->Resolve(m_Context, m_Action, m_DeviceKind) : Input::InputGlyphRef{};
        const auto* glyph = m_CurrentGlyph.Glyph;
        if (glyph)
        {
            const auto* glyphs = m_Resolver->GetGlyphSet();
            const auto texture = glyphs->GetTexture();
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
                SetSizePx(Math::Vector2(static_cast<float>(glyphs->GetCellWidth()),
                                        static_cast<float>(glyphs->GetCellHeight())));
            }
        }
        if (hadGlyph != (glyph != nullptr))
        {
            MarkRenderStateDirty();
        }
        if (auto* label = FindLabelComponent())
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

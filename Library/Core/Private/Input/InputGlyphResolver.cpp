// 入力装置に合う割当を選び、その入力コードに対応するグリフを解決する。
#include "Input/InputGlyphResolver.h"
#include "Input/InputBindingNames.h"

namespace NorvesLib::Core::Input
{
    InputGlyphResolver::InputGlyphResolver(const InputBindingSet& bindings, const InputGlyphSet& glyphs)
        : m_Bindings(&bindings), m_Glyphs(&glyphs)
    {
    }

    void InputGlyphResolver::Bind(const InputBindingSet* bindings, const InputGlyphSet* glyphs)
    {
        m_Bindings = bindings;
        m_Glyphs = glyphs;
        NotifyBindingsChanged();
    }

    void InputGlyphResolver::NotifyBindingsChanged() const
    {
        m_OnBindingsChanged.Broadcast();
    }

    InputGlyphRef InputGlyphResolver::Resolve(Identity context, Identity action, EInputDeviceKind device) const
    {
        if (!m_Bindings)
        {
            return {};
        }
        const auto* definition = m_Bindings->FindAction(context, action);
        if (!definition)
        {
            return {};
        }

        for (const auto& binding : definition->Bindings)
        {
            if (!IsSourceForDevice(binding.Source.Kind, device))
            {
                continue;
            }
            InputGlyphRef result;
            result.bAssigned = true;
            result.Source = binding.Source;
            result.LabelKey = Identity{};
            if (BuildGlyphId(result.Source, result.GlyphId) && m_Glyphs && m_Glyphs->HasTable())
            {
                const auto* glyph = m_Glyphs->FindGlyph(result.GlyphId);
                if (glyph && glyph->Family == GetGlyphFamily(result.Source.Kind))
                {
                    result.Glyph = glyph;
                }
            }
            return result;
        }
        return {};
    }

    bool InputGlyphResolver::IsSourceForDevice(EInputBindingSource kind, EInputDeviceKind device)
    {
        return device == (IsGamepadSource(kind) ? EInputDeviceKind::Gamepad : EInputDeviceKind::KeyboardMouse);
    }

    EInputGlyphFamily InputGlyphResolver::GetGlyphFamily(EInputBindingSource kind)
    {
        if (IsGamepadSource(kind))
        {
            return EInputGlyphFamily::GamepadGeneric;
        }
        return kind == EInputBindingSource::Key ? EInputGlyphFamily::Keyboard : EInputGlyphFamily::Mouse;
    }

    bool InputGlyphResolver::BuildGlyphId(const InputPhysicalSource& source, Container::AnsiString& outId)
    {
        const char* name = GetInputCodeName(source.Kind, source.Code);
        if (!name)
        {
            outId.clear();
            return false;
        }

        switch (source.Kind)
        {
        case EInputBindingSource::Key:
            outId = "kb.";
            outId += name;
            break;
        case EInputBindingSource::MouseButton:
            outId = "mouse.";
            outId += name;
            break;
        case EInputBindingSource::MouseDelta:
            outId = "mouse.move";
            break;
        case EInputBindingSource::MouseWheel:
            outId = "mouse.wheel";
            break;
        case EInputBindingSource::GamepadButton:
            switch (static_cast<GamepadButton>(source.Code))
            {
            case GamepadButton::A: name = "south"; break;
            case GamepadButton::B: name = "east"; break;
            case GamepadButton::X: name = "west"; break;
            case GamepadButton::Y: name = "north"; break;
            default: break;
            }
            outId = "pad.";
            outId += name;
            break;
        case EInputBindingSource::GamepadAxis:
        {
            const auto axis = static_cast<GamepadAxis>(source.Code);
            outId = (axis == GamepadAxis::LeftX || axis == GamepadAxis::LeftY) ? "pad.left_stick" : "pad.right_stick";
            break;
        }
        case EInputBindingSource::GamepadTrigger:
            outId = "pad.";
            outId += name;
            outId += "_trigger";
            break;
        default:
            outId.clear();
            return false;
        }
        return true;
    }
}

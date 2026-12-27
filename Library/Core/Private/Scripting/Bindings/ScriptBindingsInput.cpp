// スクリプトの Input 名前空間に、名前でアクションと生のキーの状態を読む関数を登録する。
// 固定ステップ中の Pressed は蓄積された押下を一度だけ取り出す。
#include "Scripting/Bindings/ScriptBindingContext.h"

#include "Container/StringView.h"
#include "Input/InputBindingNames.h"
#include "Input/InputMapper.h"
#include "Input/InputSystem.h"
#include "Scripting/Bindings/ScriptMathTypes.h"
#include "Scripting/ScriptBindingRegistry.h"
#include "Text/IdentityPool.h"

#include <string>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        Input::InputMappedAction GetMappedAction(Container::StringView name)
        {
            const auto* context = ScriptBindingContext::FromActiveContext();
            const auto* mapper = context != nullptr ? context->GetInputMapper() : nullptr;
            if (mapper == nullptr || name.empty())
            {
                return {};
            }
            return mapper->GetAction(Identity(name));
        }

        bool IsActive(const std::string& action)
        {
            const auto mappedAction = GetMappedAction(Container::StringView(action.data(), action.size()));
            return mappedAction.Valid && mappedAction.Active;
        }

        bool Pressed(const std::string& action)
        {
            const Container::StringView name(action.data(), action.size());
            const auto* context = ScriptBindingContext::FromActiveContext();
            auto* mapper = context != nullptr ? context->GetInputMapper() : nullptr;
            if (mapper == nullptr || name.empty())
            {
                return false;
            }

            const Identity id(name);
            if (context->IsInFixedStep())
            {
                return mapper->ConsumeFixedPress(id);
            }
            return mapper->GetAction(id).Button.Pressed;
        }

        bool Held(const std::string& action)
        {
            return GetMappedAction(Container::StringView(action.data(), action.size())).Button.Held;
        }

        bool Released(const std::string& action)
        {
            return GetMappedAction(Container::StringView(action.data(), action.size())).Button.Released;
        }

        ScriptVector2 Axis(const std::string& action)
        {
            const auto mappedAction = GetMappedAction(Container::StringView(action.data(), action.size()));
            return mappedAction.Valid ? MakeScriptVector2(mappedAction.Axis) : ScriptVector2{};
        }

        template <bool (Input::InputState::*ReadState)(Input::KeyCode) const>
        bool ReadKey(const std::string& key)
        {
            const Container::StringView name(key.data(), key.size());
            const auto* context = ScriptBindingContext::FromActiveContext();
            const auto* system = context != nullptr ? context->GetInputSystem() : nullptr;
            uint16_t code = 0;
            if (system == nullptr || name.empty() ||
                !Input::TryParseInputCodeName(Input::EInputBindingSource::Key, name.data(), name.size(), code))
            {
                return false;
            }
            return (system->GetState().*ReadState)(static_cast<Input::KeyCode>(code));
        }
    }

    bool RegisterScriptInputBindings(IScriptBindingRegistry& registry, ScriptBindingContext&)
    {
        if (!registry.SetDefaultNamespace("Input"))
        {
            return false;
        }

        const bool bRegistered =
            registry.RegisterGlobalFunction("bool IsActive(const string &in action)", asFUNCTION(IsActive), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool Pressed(const string &in action)", asFUNCTION(Pressed), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool Held(const string &in action)", asFUNCTION(Held), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool Released(const string &in action)", asFUNCTION(Released), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("Vector2 Axis(const string &in action)", asFUNCTION(Axis), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool IsKeyDown(const string &in key)",
                                            asFUNCTION(ReadKey<&Input::InputState::IsKeyDown>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool IsKeyPressed(const string &in key)",
                                            asFUNCTION(ReadKey<&Input::InputState::IsKeyPressed>), asCALL_CDECL) &&
            registry.RegisterGlobalFunction("bool IsKeyReleased(const string &in key)",
                                            asFUNCTION(ReadKey<&Input::InputState::IsKeyReleased>), asCALL_CDECL);
        return registry.SetDefaultNamespace("") && bRegistered;
    }
} // namespace NorvesLib::Core::Scripting

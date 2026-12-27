// 入力の名前とホイールの向き、修飾キーから割り当ての表示を組み立てる。
#include "InputBindingText.h"
#include "Input/InputBindingNames.h"
#include "Text/StringTable.h"

namespace Game::UI
{
    using namespace NorvesLib::Core;
    namespace CoreInput = NorvesLib::Core::Input;

    Container::AnsiString FormatInputBindingText(const StringTable& strings, const CoreInput::InputBinding& binding)
    {
        using CoreInput::EInputBindingSource;
        const auto& source = binding.Source;
        Identity labelKey = "input.unknown"_id;
        if (source.Kind == EInputBindingSource::Key || source.Kind == EInputBindingSource::MouseButton)
        {
            if (const char* name = CoreInput::GetInputCodeName(source.Kind, source.Code))
            {
                const bool bKey = source.Kind == EInputBindingSource::Key;
                Container::AnsiString key = bKey ? "input.key." : "input.mouse.";
                for (char c : Container::AnsiStringView(name))
                {
                    key.push_back(bKey && c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
                }
                labelKey = Identity(key);
            }
        }
        else if (source.Kind == EInputBindingSource::MouseWheel)
        {
            // ボタンの値が正になる回転方向を選ぶ。縦の正は上、横の正は右。
            const bool bNegative = (binding.Scale < 0.0f) != binding.Invert;
            if (source.Code == 0)
            {
                labelKey = bNegative ? "input.wheel.down"_id : "input.wheel.up"_id;
            }
            else if (source.Code == 1)
            {
                labelKey = bNegative ? "input.wheel.left"_id : "input.wheel.right"_id;
            }
        }

        Container::AnsiString text = strings.Get(labelKey);
        const auto prepend = [&](CoreInput::InputModifierMask modifier, Identity key)
        {
            if ((binding.RequiredModifiers & modifier) != 0)
            {
                const TextFormatArg args[]{{{}, strings.Get(key)}, {{}, text}};
                text = strings.Format("input.combo"_id, args);
            }
        };
        // 先頭に追加するため、表示順の逆から処理する。
        prepend(CoreInput::InputModifierAlt, "input.modifier.alt"_id);
        prepend(CoreInput::InputModifierShift, "input.modifier.shift"_id);
        prepend(CoreInput::InputModifierCtrl, "input.modifier.ctrl"_id);
        return text;
    }
} // namespace Game::UI

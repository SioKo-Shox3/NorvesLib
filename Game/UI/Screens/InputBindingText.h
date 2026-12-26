// 操作の割り当てを現在の言語で表示する。
#pragma once

#include "Container/String.h"

namespace NorvesLib::Core
{
    class StringTable;

    namespace Input
    {
        struct InputBinding;
    }
} // namespace NorvesLib::Core

namespace Game::UI
{
    NorvesLib::Core::Container::AnsiString FormatInputBindingText(
        const NorvesLib::Core::StringTable& strings, const NorvesLib::Core::Input::InputBinding& binding);
} // namespace Game::UI

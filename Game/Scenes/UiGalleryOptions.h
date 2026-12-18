// UI ギャラリーで開く画面と表示倍率の起動引数を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"

#include <cstdint>

namespace Game::Scenes
{
    enum class EUiGalleryScreen : uint8_t
    {
        Title,
        Pause,
        Settings,
        Save,
        Credits,
        ConfirmQuit,
        Ending,
        Map,
    };

    struct UiGalleryOptions
    {
        EUiGalleryScreen Screen = EUiGalleryScreen::Title;
        float UiScale = 1.0f;
        bool bScreenSpecified = false;
        bool bScaleSpecified = false;
    };

    /// --ui-screen と --ui-scale だけを読み、失敗した場合は out を既定値に戻して理由を返す。
    bool ParseUiGalleryArguments(
        const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& args,
        UiGalleryOptions& out, NorvesLib::Core::Container::String& outError);

    /// ログに記録する画面名を --ui-screen と同じ表記で返す。
    const char* UiGalleryScreenName(EUiGalleryScreen screen) noexcept;
} // namespace Game::Scenes

#endif

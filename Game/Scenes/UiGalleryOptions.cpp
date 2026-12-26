// UI ギャラリーの起動引数を読み、画面名と表示倍率を検証する。
#include "Scenes/UiGalleryOptions.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/StringView.h"

#include <charconv>
#include <cmath>

using NorvesLib::Core::Container::String;
using NorvesLib::Core::Container::StringView;
using NorvesLib::Core::Container::VariableArray;

namespace Game::Scenes
{
    namespace
    {
        struct ScreenEntry
        {
            EUiGalleryScreen Screen;
            const char* Name;
        };

        constexpr ScreenEntry kScreens[] = {
            {EUiGalleryScreen::Title, "title"},
            {EUiGalleryScreen::Pause, "pause"},
            {EUiGalleryScreen::Settings, "settings"},
            {EUiGalleryScreen::Save, "save"},
            {EUiGalleryScreen::Credits, "credits"},
            {EUiGalleryScreen::ConfirmQuit, "confirm-quit"},
            {EUiGalleryScreen::Ending, "ending"},
            {EUiGalleryScreen::Map, "map"},
        };

        bool TryParseScreen(StringView value, EUiGalleryScreen& outScreen)
        {
            for (const auto& entry : kScreens)
            {
                if (value.compare(entry.Name) == 0)
                {
                    outScreen = entry.Screen;
                    return true;
                }
            }
            return false;
        }

        bool TryParseScale(StringView value, float& outScale)
        {
            if (!value.empty() && value.front() == '+')
            {
                value.remove_prefix(1);
            }
            // 境界の外の値が float への丸めで範囲に入らないよう、変換前に判定する。
            double scale = 0.0;
            const auto result = std::from_chars(value.begin(), value.end(), scale);
            if (result.ec != std::errc{} || result.ptr != value.end() || !std::isfinite(scale) ||
                scale < 0.5 || scale > 2.5)
            {
                return false;
            }
            outScale = static_cast<float>(scale);
            return true;
        }
    } // namespace

    bool ParseUiGalleryArguments(const VariableArray<String>& args, UiGalleryOptions& out, String& outError)
    {
        out = UiGalleryOptions{};
        outError.clear();
        UiGalleryOptions parsed;
        for (const String& argument : args)
        {
            const StringView text(argument);
            const auto separator = text.find('=');
            const StringView option = text.substr(0, separator);
            const StringView value = separator == StringView::npos ? StringView("") : text.substr(separator + 1);
            if (option.compare("--ui-screen") == 0)
            {
                if (parsed.bScreenSpecified)
                {
                    outError = "--ui-screen は一度だけ指定してください。";
                    return false;
                }
                if (value.empty())
                {
                    outError = "--ui-screen= の後に画面名を指定してください。";
                    return false;
                }
                if (!TryParseScreen(value, parsed.Screen))
                {
                    outError = "--ui-screen で指定した画面名が見つかりません。";
                    return false;
                }
                parsed.bScreenSpecified = true;
            }
            else if (option.compare("--ui-scale") == 0)
            {
                if (parsed.bScaleSpecified)
                {
                    outError = "--ui-scale は一度だけ指定してください。";
                    return false;
                }
                if (!TryParseScale(value, parsed.UiScale))
                {
                    outError = "--ui-scale= の後に 0.5 以上 2.5 以下の数値を指定してください。";
                    return false;
                }
                parsed.bScaleSpecified = true;
            }
        }
        out = parsed;
        return true;
    }

    const char* UiGalleryScreenName(EUiGalleryScreen screen) noexcept
    {
        for (const auto& entry : kScreens)
        {
            if (entry.Screen == screen)
            {
                return entry.Name;
            }
        }
        return "unknown";
    }
} // namespace Game::Scenes

#endif

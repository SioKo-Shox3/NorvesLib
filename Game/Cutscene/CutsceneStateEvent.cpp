// 登録されたキーの型に合わせて state.set の値を変換し、ゲームの状態を書き換える。
#include "CutsceneStateEvent.h"

#include "Cinematic/Timeline.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Save/GameStateStore.h"
#include <charconv>
#include <cmath>
#include <type_traits>

namespace Game::Cutscene
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;

    namespace
    {
        template <typename T>
        bool TryParseNumber(const Container::String& text, T& out)
        {
            const char* end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, out);
            return result.ec == std::errc{} && result.ptr == end;
        }

        bool TryConvert(const TimelineEventArg& arg, bool& out)
        {
            if (arg.Type == TimelineEventArgType::Bool)
            {
                out = arg.bBoolValue;
                return true;
            }
            if (arg.Type != TimelineEventArgType::String ||
                (arg.StringValue != "true" && arg.StringValue != "false"))
            {
                return false;
            }
            out = arg.StringValue == "true";
            return true;
        }

        bool TryConvert(const TimelineEventArg& arg, int64_t& out)
        {
            if (arg.Type == TimelineEventArgType::String)
            {
                return TryParseNumber(arg.StringValue, out);
            }

            // int64 の最大値は double にすると 2^63 に丸まるため、上限だけを範囲から除く。
            constexpr double Limit = 0x1p63;
            const double number = arg.NumberValue;
            if (arg.Type != TimelineEventArgType::Number || !std::isfinite(number) ||
                number < -Limit || number >= Limit || std::trunc(number) != number)
            {
                return false;
            }
            out = static_cast<int64_t>(number);
            return true;
        }

        bool TryConvert(const TimelineEventArg& arg, double& out)
        {
            if (arg.Type == TimelineEventArgType::Number)
            {
                out = arg.NumberValue;
                return true;
            }
            return arg.Type == TimelineEventArgType::String && TryParseNumber(arg.StringValue, out);
        }

#if NORVES_ENABLE_LOGGING
        template <typename T>
        void LogSet(Identity key, T value)
        {
            char buffer[64];
            const char* text;
            if constexpr (std::is_same_v<T, bool>)
            {
                text = value ? "true" : "false";
            }
            else
            {
                const auto result = std::to_chars(buffer, buffer + sizeof(buffer) - 1, value);
                *result.ptr = '\0';
                text = result.ec == std::errc{} ? buffer : "変換失敗";
            }
            NORVES_LOG_INFO("Cutscene", "CUTSCENE_STATE stage=set key=%s value=%s", key.GetView().data(), text);
        }
#endif
    } // namespace

    bool CutsceneStateEvent::TryApply(const TimelineEvent& event, Save::GameStateStore& store)
    {
        if (event.Name != TimelineStateSetEventName)
        {
            return false;
        }

        const TimelineEventArg* keyArg = nullptr;
        const TimelineEventArg* valueArg = nullptr;
        for (const auto& arg : event.Args)
        {
            if (arg.Key == TimelineStateSetKeyArg)
                keyArg = &arg;
            else if (arg.Key == TimelineStateSetValueArg)
                valueArg = &arg;
        }

        const Identity key = keyArg && keyArg->Type == TimelineEventArgType::String
            ? Identity(keyArg->StringValue) : Identity{};
        const auto warn = [&](const char* message)
        {
#if NORVES_ENABLE_LOGGING
            if (m_WarnedKeys.emplace(key).second)
            {
                NORVES_LOG_WARNING("Cutscene", "CUTSCENE_STATE stage=failed key=%s %s",
                                   key.IsValid() ? key.GetView().data() : "", message);
            }
#else
            (void)message;
#endif
        };

        if (!key.IsValid() || !valueArg)
        {
            warn("空でない文字列の key と、書き込む value が必要です。");
            return true;
        }

        const auto apply = [&](auto value, auto setter, const char* conversionError)
        {
            if (!TryConvert(*valueArg, value))
            {
                warn(conversionError);
                return;
            }
            if (!(store.*setter)(key, value))
            {
                warn("ゲームの状態を書き込めませんでした。");
                return;
            }
#if NORVES_ENABLE_LOGGING
            LogSet(key, value);
#endif
        };

        bool boolValue = false;
        int64_t intValue = 0;
        double doubleValue = 0.0;
        if (store.TryGetBool(key, boolValue))
            apply(boolValue, &Save::GameStateStore::SetBool, "value を bool に変換できません。");
        else if (store.TryGetInt64(key, intValue))
            apply(intValue, &Save::GameStateStore::SetInt64, "value を int64 に変換できません。");
        else if (store.TryGetDouble(key, doubleValue))
            apply(doubleValue, &Save::GameStateStore::SetDouble, "value を double に変換できません。");
        else
            warn("キーが登録されていません。");
        return true;
    }

    void CutsceneStateEvent::Reset()
    {
#if NORVES_ENABLE_LOGGING
        m_WarnedKeys.clear();
#endif
    }
} // namespace Game::Cutscene

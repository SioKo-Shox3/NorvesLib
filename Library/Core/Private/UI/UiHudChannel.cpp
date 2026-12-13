// HUD の表示方針を読み込み、実時間で各チャンネルの不透明度を更新する。
#include "UI/UiHudChannel.h"
#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace NorvesLib::Core::UI
{
    namespace
    {
        bool ReadFloat(const JsonValue& value, float& out)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || std::abs(number) > FLT_MAX)
            {
                return false;
            }
            out = static_cast<float>(number);
            return true;
        }

        bool ReadDuration(const JsonValue& object, const char* key, float& seconds)
        {
            const auto value = object.FindMember(key);
            if (!value.IsValid())
            {
                return true;
            }
            if (value.IsNumber() && value.AsNumber() < 0.0)
            {
                seconds = 0.0f;
                return true;
            }
            return ReadFloat(value, seconds);
        }

        bool ReadAnchorPair(const JsonValue& anchor, const char* key, Math::Vector2& pair)
        {
            const auto value = anchor.FindMember(key);
            return !value.IsValid() ||
                   (value.IsArray() && value.GetArraySize() == 2 &&
                    ReadFloat(value.GetArrayElement(0), pair.x) && ReadFloat(value.GetArrayElement(1), pair.y));
        }

        bool ReadPolicy(const JsonValue& object, UiHudChannelPolicy& policy)
        {
            if (!object.IsObject() || !ReadDuration(object, "fadeInSeconds", policy.FadeInSeconds) ||
                !ReadDuration(object, "fadeOutSeconds", policy.FadeOutSeconds))
            {
                return false;
            }
            const auto visible = object.FindMember("visible");
            if (visible.IsValid() && !visible.IsBoolean())
            {
                return false;
            }
            policy.bVisibleByDefault = visible.AsBool(policy.bVisibleByDefault);
            const auto anchor = object.FindMember("anchor");
            policy.bHasAnchor = anchor.IsValid();
            return !policy.bHasAnchor ||
                   (anchor.IsObject() && ReadAnchorPair(anchor, "min", policy.Anchor.Min) &&
                    ReadAnchorPair(anchor, "max", policy.Anchor.Max) && ReadAnchorPair(anchor, "pivot", policy.Anchor.Pivot) &&
                    ReadAnchorPair(anchor, "offsetDp", policy.Anchor.OffsetDp) && ReadAnchorPair(anchor, "sizeDp", policy.Anchor.SizeDp));
        }

        float AdvanceAlpha(float alpha, bool bVisible, float seconds, float delta)
        {
            if (seconds == 0.0f)
            {
                return bVisible ? 1.0f : 0.0f;
            }
            const float step = delta / seconds;
            return bVisible ? std::min(1.0f, alpha + step) : std::max(0.0f, alpha - step);
        }
    }

    bool UiHudChannels::ParsePolicyJson(const Container::String& jsonText)
    {
        JsonDocument document;
        return JsonDocument::TryParse(jsonText, document) && ApplyPolicy(document.GetRoot());
    }

    bool UiHudChannels::LoadPolicy(const Asset::AssetFileReader& reader, Container::AnsiStringView path)
    {
        const auto file = reader.Read(path);
        if (file.Status == Asset::AssetReadStatus::FileNotFound)
        {
            LOG_WARNING("HUD の方針ファイルが見つからないため、空の方針を使用します。");
            m_Channels.clear();
            return true;
        }
        if (!file.Succeeded())
        {
            return false;
        }
        auto bytes = file.Blob.GetSpan();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = bytes.subspan(3);
        }
        JsonDocument document;
        return JsonDocument::TryParseUtf8(bytes, document) && ApplyPolicy(document.GetRoot());
    }

    bool UiHudChannels::ApplyPolicy(const JsonValue& root)
    {
        const auto channels = root.FindMember("channels");
        if (root.FindMember("version").AsNumber() != 1.0 || !channels.IsObject())
        {
            return false;
        }

        ChannelMap parsed;
        parsed.reserve(channels.GetObjectSize());
        for (size_t i = 0; i < channels.GetObjectSize(); ++i)
        {
            ChannelState state;
            if (!ReadPolicy(channels.GetMemberValue(i), state.Policy))
            {
                return false;
            }
            state.bVisible = state.Policy.bVisibleByDefault;
            state.Alpha = state.bVisible ? 1.0f : 0.0f;
            if (!parsed.emplace(Identity(channels.GetMemberName(i)), state).second)
            {
                return false;
            }
        }
        m_Channels.swap(parsed);
        return true;
    }

    const UiHudChannels::ChannelState* UiHudChannels::FindChannel(Container::AnsiStringView channel) const
    {
        const auto found = m_Channels.find(Identity(channel));
        return found != m_Channels.end() ? &found->second : nullptr;
    }

    void UiHudChannels::SetVisible(Container::AnsiStringView channel, bool bVisible)
    {
        auto& state = m_Channels[Identity(channel)];
        state.bVisible = bVisible;
        const float seconds = bVisible ? state.Policy.FadeInSeconds : state.Policy.FadeOutSeconds;
        if (seconds == 0.0f)
        {
            state.Alpha = bVisible ? 1.0f : 0.0f;
        }
    }

    bool UiHudChannels::IsVisible(Container::AnsiStringView channel) const
    {
        const auto* state = FindChannel(channel);
        return !state || state->bVisible;
    }

    void UiHudChannels::Tick(float realDeltaSeconds)
    {
        const float delta = std::isfinite(realDeltaSeconds) ? std::max(0.0f, realDeltaSeconds) : 0.0f;
        m_HudAlpha = AdvanceAlpha(m_HudAlpha, !m_bHudHidden, kHudFadeSeconds, delta);
        for (auto& entry : m_Channels)
        {
            auto& state = entry.second;
            const float seconds = state.bVisible ? state.Policy.FadeInSeconds : state.Policy.FadeOutSeconds;
            state.Alpha = AdvanceAlpha(state.Alpha, state.bVisible, seconds, delta);
        }
    }

    float UiHudChannels::GetAlpha(Container::AnsiStringView channel) const
    {
        const auto* state = FindChannel(channel);
        return state ? state->Alpha * m_HudAlpha : m_HudAlpha;
    }

    const UiHudChannelPolicy* UiHudChannels::FindPolicy(Container::AnsiStringView channel) const
    {
        const auto* state = FindChannel(channel);
        return state ? &state->Policy : nullptr;
    }

    const UiAnchor* UiHudChannels::FindAnchor(Container::AnsiStringView channel) const
    {
        const auto* policy = FindPolicy(channel);
        return policy && policy->bHasAnchor ? &policy->Anchor : nullptr;
    }

    void UiHudChannels::Clear()
    {
        m_Channels.clear();
        m_bHudHidden = false;
        m_HudAlpha = 1.0f;
    }
} // namespace NorvesLib::Core::UI

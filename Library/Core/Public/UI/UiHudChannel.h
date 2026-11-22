// HUD の名前付きの表示と方針。
#pragma once

#include "Text/IdentityPool.h"
#include "UI/UiTypes.h"

namespace NorvesLib::Core
{
    class JsonValue;

    namespace Asset
    {
        class AssetFileReader;
    }
}

namespace NorvesLib::Core::UI
{
    struct UiHudChannelPolicy
    {
        bool bVisibleByDefault = true;
        bool bHasAnchor = false;
        UiAnchor Anchor;
        float FadeInSeconds = 0.15f;
        float FadeOutSeconds = 0.15f;
    };

    /// GameThread 専用。実時間で進み、ゲームのポーズや時間倍率に左右されない。
    /// 既定の方針は空で、チャンネル名はゲーム側が決める。
    class UiHudChannels
    {
    public:
        static constexpr const char* kDefaultPolicyPath = "UI/ui_hud_policy.json";
        /// HUD 全体の表示・非表示は 0.15 秒で直線的に切り替える。
        static constexpr float kHudFadeSeconds = 0.15f;

        /// 成功時は各チャンネルを新しい方針の初期値に戻す。HUD 全体の状態は保つ。
        bool ParsePolicyJson(const Container::String& jsonText);
        /// ファイルが無ければ空の方針を使う。読み取りや解析に失敗した場合は元の方針を保つ。
        bool LoadPolicy(const Asset::AssetFileReader& reader, Container::AnsiStringView path = kDefaultPolicyPath);
        void SetVisible(Container::AnsiStringView channel, bool bVisible);
        /// HUD 全体の非表示にかかわらず、チャンネル自身の目標を返す。
        bool IsVisible(Container::AnsiStringView channel) const;
        void SetHudHidden(bool bHidden) { m_bHudHidden = bHidden; }
        bool IsHudHidden() const { return m_bHudHidden; }
        void Tick(float realDeltaSeconds);
        /// チャンネルと HUD 全体の不透明度の積を返す。
        float GetAlpha(Container::AnsiStringView channel) const;
        /// 方針を読み替えるか Clear するまで有効。アンカーが無ければ nullptr。
        const UiAnchor* FindAnchor(Container::AnsiStringView channel) const;
        const UiHudChannelPolicy* FindPolicy(Container::AnsiStringView channel) const;
        void Clear();

    private:
        struct ChannelState
        {
            UiHudChannelPolicy Policy;
            bool bVisible = true;
            float Alpha = 1.0f;
        };

        using ChannelMap = Container::UnorderedMap<Identity, ChannelState, Identity::Hasher>;
        bool ApplyPolicy(const JsonValue& root);
        const ChannelState* FindChannel(Container::AnsiStringView channel) const;

        ChannelMap m_Channels;
        float m_HudAlpha = 1.0f;
        bool m_bHudHidden = false;
    };
} // namespace NorvesLib::Core::UI

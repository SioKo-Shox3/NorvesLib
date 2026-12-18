// 設定画面で音量、言語、UI の倍率とアクセシビリティの設定を読み書きする。
#pragma once

#include "Settings/AccessibilitySettings.h"
#include "Text/IdentityPool.h"
#include <cstdint>

namespace NorvesLib::Core
{
    class StringTable;

    namespace Save
    {
        class SettingsStore;
    }

    namespace UI
    {
        class UiSystem;
    }
} // namespace NorvesLib::Core

namespace Game::UI
{
    enum class ESettingsVolume : uint8_t
    {
        Master,
        Effect,
        Ambience
    };

    enum class ESettingsAccessibility : uint8_t
    {
        MotionBlur,
        FilmGrain,
        Bloom,
        Vignette,
        FlashReduction,
        Contrast,
        Fov,
        CameraShake,
        SpeedEffects
    };

    /// GameThread 専用。Attach で借りた参照は Detach まで有効に保つ。
    class SettingsModel
    {
    public:
        void Attach(NorvesLib::Core::Save::SettingsStore* store, NorvesLib::Core::UI::UiSystem& ui,
                    NorvesLib::Core::StringTable& strings);
        /// 保存は行わない。変更を残す場合は先に SaveIfDirty を呼ぶ。
        void Detach();
        bool HasStore() const { return m_Store != nullptr; }

        float GetVolume(ESettingsVolume volume) const;
        void SetVolume(ESettingsVolume volume, float value);

        float GetAccessibility(ESettingsAccessibility field) const;
        void SetAccessibility(ESettingsAccessibility field, float value);

        // UI の倍率はすぐに反映し、保存先があればアクセシビリティの設定と一緒に保存する。
        float GetUiScale() const;
        void SetUiScale(float scale);

        NorvesLib::Core::Identity GetLanguageLabelKey() const;
        /// 正なら次の言語、負なら前の言語に切り替える。
        bool CycleLanguage(int direction);

        bool IsDirty() const { return m_bDirty; }
        bool SaveIfDirty();

    private:
        void UpdateAccessibility(const Game::Settings::AccessibilitySettings& value);

        NorvesLib::Core::Save::SettingsStore* m_Store = nullptr;
        NorvesLib::Core::UI::UiSystem* m_Ui = nullptr;
        NorvesLib::Core::StringTable* m_Strings = nullptr;
        Game::Settings::AccessibilitySettings m_Accessibility;
        bool m_bDirty = false;
    };
} // namespace Game::UI

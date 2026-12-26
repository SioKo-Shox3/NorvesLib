// 音量、言語、UI の倍率とアクセシビリティの設定を変更し、画面を閉じるときに保存する。
#include "SettingsModel.h"
#include "Asset/AssetFileReader.h"
#include "Logging/LogMacros.h"
#include "Save/SettingsStore.h"
#include "Settings/AccessibilityController.h"
#include "Settings/AccessibilitySettings.h"
#include "Text/StringTable.h"
#include "UI/UiSystem.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::literals;
    using namespace NorvesLib::Core::UI;
    using NorvesLib::Core::Rendering::AccessibilityColorVisionMode;
    using NorvesLib::Core::Rendering::AccessibilityOutlineMode;
    using NorvesLib::Core::Save::SettingsStore;
    using NorvesLib::Core::Save::UserSettings;

    namespace
    {
        // ESettingsVolume の順に、読み書きする欄を並べる。
        constexpr float UserSettings::* kVolumeFields[] = {
            &UserSettings::MasterVolume,
            &UserSettings::EffectVolume,
            &UserSettings::AmbienceVolume,
        };

        auto FindAccessibilityField(auto& settings, ESettingsAccessibility field) -> decltype(&settings.FovScale)
        {
            switch (field)
            {
            case ESettingsAccessibility::MotionBlur:
                return &settings.Render.MotionBlurScale;
            case ESettingsAccessibility::FilmGrain:
                return &settings.Render.FilmGrainScale;
            case ESettingsAccessibility::Bloom:
                return &settings.Render.BloomScale;
            case ESettingsAccessibility::Vignette:
                return &settings.Render.VignetteScale;
            case ESettingsAccessibility::FlashReduction:
                return &settings.Render.FlashReduction;
            case ESettingsAccessibility::Contrast:
                return &settings.Render.ContrastGain;
            case ESettingsAccessibility::ColorVisionStrength:
                return &settings.Render.ColorVisionStrength;
            case ESettingsAccessibility::Fov:
                return &settings.FovScale;
            case ESettingsAccessibility::CameraShake:
                return &settings.ShakeScale;
            case ESettingsAccessibility::SpeedEffects:
                return &settings.SpeedEffectsScale;
            case ESettingsAccessibility::OutlineStrength:
                return &settings.Render.Outline.Strength;
            case ESettingsAccessibility::OutlineWidth:
                return &settings.Render.Outline.WidthPx;
            }
            return nullptr;
        }

        struct ColorVisionModeEntry
        {
            AccessibilityColorVisionMode Mode;
            Identity LabelKey;
        };

        constexpr ColorVisionModeEntry kColorVisionModes[] = {
            {AccessibilityColorVisionMode::None, "settings.accessibility.color_vision.none"_id},
            {AccessibilityColorVisionMode::Protan, "settings.accessibility.color_vision.protan"_id},
            {AccessibilityColorVisionMode::Deutan, "settings.accessibility.color_vision.deutan"_id},
            {AccessibilityColorVisionMode::Tritan, "settings.accessibility.color_vision.tritan"_id},
        };

        size_t FindColorVisionMode(AccessibilityColorVisionMode mode)
        {
            for (size_t i = 0; i < std::size(kColorVisionModes); ++i)
            {
                if (kColorVisionModes[i].Mode == mode)
                {
                    return i;
                }
            }
            return 0;
        }

        struct LanguageEntry
        {
            const char* Code;
            Identity LabelKey;
        };

        constexpr LanguageEntry kLanguages[] = {
            {"ja", "settings.language.ja"_id},
        };
        constexpr size_t kLanguageCount = std::size(kLanguages);

        size_t FindLanguage(Container::AnsiStringView code)
        {
            for (size_t i = 0; i < kLanguageCount; ++i)
            {
                if (code == Container::AnsiStringView(kLanguages[i].Code))
                {
                    return i;
                }
            }
            return kLanguageCount;
        }

        bool TryActivateLanguage(StringTable& strings, Container::AnsiStringView code)
        {
            if (strings.SetActiveLanguage(code))
            {
                return true;
            }
            const Asset::AssetFileReader reader;
            return strings.LoadLanguage(code, reader) && strings.SetActiveLanguage(code);
        }
    } // namespace

    void ApplySavedLanguage(const SettingsStore* store, StringTable& strings)
    {
        const auto saved = store ? Container::AnsiStringView(store->Get().Language) : Container::AnsiStringView{};
        if (!saved.empty() && saved != strings.GetActiveLanguage())
        {
            const size_t index = FindLanguage(saved);
            if (index == kLanguageCount)
            {
                NORVES_LOG_WARNING("SettingsModel", "保存した言語には対応していません。");
            }
            else if (!TryActivateLanguage(strings, kLanguages[index].Code))
            {
                NORVES_LOG_WARNING("SettingsModel", "保存した言語「%s」に切り替えられませんでした。", kLanguages[index].Code);
            }

            // Canvas を作らない起動では、UI の初期化で既定の言語が選ばれない。
            const auto defaultLanguage = UiSystemInitDesc{}.DefaultLanguage;
            if (strings.GetActiveLanguage().empty() && saved != defaultLanguage)
            {
                TryActivateLanguage(strings, defaultLanguage);
            }
        }

#if NORVES_ENABLE_LOGGING
        const auto active = strings.GetActiveLanguage();
        const auto language = active.empty() ? Container::AnsiStringView("none") : active;
        NORVES_LOG_INFO("SettingsModel", "UI_LANGUAGE language=%.*s source=%s",
                        static_cast<int>(language.size()), language.data(), !saved.empty() && saved == active ? "saved" : "default");
#endif
    }

    void SettingsModel::Attach(SettingsStore* store, UiSystem& ui, StringTable& strings)
    {
        if (m_Store != store)
        {
            m_bDirty = false;
        }
        m_Store = store;
        m_Ui = &ui;
        m_Strings = &strings;
    }

    void SettingsModel::Detach()
    {
        m_Store = nullptr;
        m_Ui = nullptr;
        m_Strings = nullptr;
        m_bDirty = false;
    }

    float SettingsModel::GetVolume(ESettingsVolume volume) const
    {
        const auto index = static_cast<size_t>(volume);
        return m_Store && index < std::size(kVolumeFields) ? m_Store->Get().*kVolumeFields[index] : 1.0f;
    }

    void SettingsModel::SetVolume(ESettingsVolume volume, float value)
    {
        const auto index = static_cast<size_t>(volume);
        if (!m_Store || index >= std::size(kVolumeFields))
        {
            return;
        }

        const auto field = kVolumeFields[index];
        const float level = std::isnan(value) ? 1.0f : std::clamp(value, 0.0f, 1.0f);
        if (m_Store->Get().*field == level)
        {
            return;
        }
        auto settings = m_Store->Get();
        settings.*field = level;
        if (m_Store->Set(settings))
        {
            m_bDirty = true;
        }
    }

    float SettingsModel::GetAccessibility(ESettingsAccessibility field) const
    {
        const auto* value = FindAccessibilityField(Game::Settings::GetAppliedAccessibilitySettings(), field);
        return value ? *value : 1.0f;
    }

    void SettingsModel::SetAccessibility(ESettingsAccessibility field, float value)
    {
        if (!m_Store)
        {
            return;
        }
        auto edited = Game::Settings::GetAppliedAccessibilitySettings();
        if (auto* target = FindAccessibilityField(edited, field))
        {
            *target = value;
            if (Game::Settings::CommitAccessibilitySettings(m_Store, edited))
            {
                m_bDirty = true;
            }
        }
    }

    Identity SettingsModel::GetColorVisionModeLabelKey() const
    {
        const auto mode = Game::Settings::GetAppliedAccessibilitySettings().Render.ColorVisionMode;
        return kColorVisionModes[FindColorVisionMode(mode)].LabelKey;
    }

    void SettingsModel::CycleColorVisionMode()
    {
        if (!m_Store)
        {
            return;
        }
        auto edited = Game::Settings::GetAppliedAccessibilitySettings();
        const size_t current = FindColorVisionMode(edited.Render.ColorVisionMode);
        edited.Render.ColorVisionMode = kColorVisionModes[(current + 1) % std::size(kColorVisionModes)].Mode;
        if (Game::Settings::CommitAccessibilitySettings(m_Store, edited))
        {
            m_bDirty = true;
        }
    }

    AccessibilityOutlineMode SettingsModel::GetOutlineMode() const
    {
        return Game::Settings::GetAppliedAccessibilitySettings().Render.Outline.Mode;
    }

    void SettingsModel::CycleOutlineMode(int direction)
    {
        if (!m_Store || direction == 0)
        {
            return;
        }
        auto edited = Game::Settings::GetAppliedAccessibilitySettings();
        auto& mode = edited.Render.Outline.Mode;
        using Mode = AccessibilityOutlineMode;
        switch (mode)
        {
        case Mode::Off:
            mode = direction > 0 ? Mode::Subtle : Mode::Strong;
            break;
        case Mode::Subtle:
            mode = direction > 0 ? Mode::Strong : Mode::Off;
            break;
        case Mode::Strong:
            mode = direction > 0 ? Mode::Off : Mode::Subtle;
            break;
        }
        if (Game::Settings::CommitAccessibilitySettings(m_Store, edited))
        {
            m_bDirty = true;
        }
    }

    bool SettingsModel::GetOutlineOccludedVisible() const
    {
        return Game::Settings::GetAppliedAccessibilitySettings().Render.Outline.bOccludedVisible;
    }

    void SettingsModel::SetOutlineOccludedVisible(bool bVisible)
    {
        if (!m_Store)
        {
            return;
        }
        auto edited = Game::Settings::GetAppliedAccessibilitySettings();
        edited.Render.Outline.bOccludedVisible = bVisible;
        if (Game::Settings::CommitAccessibilitySettings(m_Store, edited))
        {
            m_bDirty = true;
        }
    }

    Game::Settings::EPromptTheme SettingsModel::GetPromptTheme() const
    {
        return Game::Settings::GetAppliedAccessibilitySettings().PromptTheme;
    }

    void SettingsModel::CyclePromptTheme()
    {
        if (!m_Store)
        {
            return;
        }
        using Theme = Game::Settings::EPromptTheme;
        auto edited = Game::Settings::GetAppliedAccessibilitySettings();
        edited.PromptTheme = edited.PromptTheme == Theme::HighContrast ? Theme::Default : Theme::HighContrast;
        if (Game::Settings::CommitAccessibilitySettings(m_Store, edited))
        {
            m_bDirty = true;
        }
    }

    float SettingsModel::GetUiScale() const
    {
        return m_Ui ? m_Ui->GetScaleModel().GetUserScale() : 1.0f;
    }

    void SettingsModel::SetUiScale(float scale)
    {
        if (!m_Ui)
        {
            return;
        }
        m_Ui->SetUserScale(std::isnan(scale) ? 1.0f : std::clamp(scale, kUiScaleMin, kUiScaleMax));
        if (m_Store)
        {
            auto edited = Game::Settings::GetAppliedAccessibilitySettings();
            edited.UiScale = GetUiScale();
            if (Game::Settings::CommitAccessibilitySettings(m_Store, edited))
            {
                m_bDirty = true;
            }
        }
    }

    Identity SettingsModel::GetLanguageLabelKey() const
    {
        const size_t index = m_Strings ? FindLanguage(m_Strings->GetActiveLanguage()) : kLanguageCount;
        return index < kLanguageCount ? kLanguages[index].LabelKey : Identity{};
    }

    bool SettingsModel::CycleLanguage(int direction)
    {
        if (!m_Store || !m_Strings)
        {
            NORVES_LOG_WARNING("SettingsModel", "設定の保存先がないため、言語を切り替えられません。");
            return false;
        }
        if (direction == 0)
        {
            return false;
        }

        const size_t current = FindLanguage(m_Strings->GetActiveLanguage());
        const size_t step = direction > 0 ? 1 : kLanguageCount - 1;
        const size_t next = current == kLanguageCount ? 0 : (current + step) % kLanguageCount;
        const char* code = kLanguages[next].Code;

        if (!TryActivateLanguage(*m_Strings, code))
        {
            NORVES_LOG_WARNING("SettingsModel", "言語を「%s」に切り替えられませんでした。", code);
            return false;
        }

        if (m_Store->Get().Language != code)
        {
            auto settings = m_Store->Get();
            settings.Language = code;
            if (m_Store->Set(settings))
            {
                m_bDirty = true;
            }
        }
        return true;
    }
} // namespace Game::UI

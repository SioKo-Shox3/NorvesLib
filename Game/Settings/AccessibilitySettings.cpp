// アクセシビリティ設定の値を補正し、保存データと外部ファイルに共通の JSON を読み書きする。
#include "Settings/AccessibilitySettings.h"

#include "Platform/PlatformFile.h"
#include "Save/SettingsStore.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include "UI/UiScaleModel.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace Game::Settings
{
    namespace Core = NorvesLib::Core;
    using Core::Container::String;
    using Core::JsonDocument;
    using Core::JsonValue;
    using Core::JsonWriter;
    using Core::Rendering::AccessibilityColorVisionMode;
    using Core::Rendering::AccessibilityOutlineMode;

    namespace
    {
        bool ReadNumber(JsonValue object, const char* key, float& value, String& error)
        {
            const auto item = object.FindMember(key);
            if (!item.IsValid())
            {
                return true;
            }
            if (!item.IsNumber())
            {
                error = key;
                error.append(" には数値を指定してください。");
                return false;
            }
            // float に収まらない有限値も、変換後に各項目の上限・下限へ補正できるようにする。
            constexpr double limit = std::numeric_limits<float>::max();
            value = static_cast<float>(std::clamp(item.AsNumber(), -limit, limit));
            return true;
        }

        bool ReadOutline(JsonValue object, Core::Rendering::AccessibilityOutlineSettings& outline, String& error)
        {
            if (!object.IsValid())
            {
                return true;
            }
            if (!object.IsObject())
            {
                error = "outline には JSON オブジェクトを指定してください。";
                return false;
            }
            const auto mode = object.FindMember("mode");
            if (mode.IsValid())
            {
                const auto& name = mode.AsString();
                if (name == "off")
                {
                    outline.Mode = AccessibilityOutlineMode::Off;
                }
                else if (name == "subtle")
                {
                    outline.Mode = AccessibilityOutlineMode::Subtle;
                }
                else if (name == "strong")
                {
                    outline.Mode = AccessibilityOutlineMode::Strong;
                }
                else
                {
                    error = "outline.mode には「off」「subtle」「strong」のいずれかを指定してください。";
                    return false;
                }
            }
            const auto visible = object.FindMember("occludedVisible");
            if (visible.IsValid())
            {
                if (!visible.IsBoolean())
                {
                    error = "outline.occludedVisible には true または false を指定してください。";
                    return false;
                }
                outline.bOccludedVisible = visible.AsBool();
            }
            return ReadNumber(object, "strength", outline.Strength, error) &&
                   ReadNumber(object, "widthPx", outline.WidthPx, error);
        }

        bool ReadColorVision(JsonValue object, Core::Rendering::AccessibilityRenderSettings& render, String& error)
        {
            if (!object.IsValid())
            {
                return true;
            }
            if (!object.IsObject())
            {
                error = "colorVision には JSON オブジェクトを指定してください。";
                return false;
            }
            const auto mode = object.FindMember("mode");
            if (mode.IsValid())
            {
                const auto& name = mode.AsString();
                if (name == "none")
                {
                    render.ColorVisionMode = AccessibilityColorVisionMode::None;
                }
                else if (name == "protan")
                {
                    render.ColorVisionMode = AccessibilityColorVisionMode::Protan;
                }
                else if (name == "deutan")
                {
                    render.ColorVisionMode = AccessibilityColorVisionMode::Deutan;
                }
                else if (name == "tritan")
                {
                    render.ColorVisionMode = AccessibilityColorVisionMode::Tritan;
                }
                else
                {
                    error = "colorVision.mode には「none」「protan」「deutan」「tritan」のいずれかを指定してください。";
                    return false;
                }
            }
            return ReadNumber(object, "strength", render.ColorVisionStrength, error);
        }

        bool ReadSettingsObject(JsonValue root, AccessibilitySettings& out, String& error)
        {
            if (!root.IsObject())
            {
                error = "アクセシビリティ設定は JSON オブジェクトで指定してください。";
                return false;
            }

            AccessibilitySettings next;
            auto& render = next.Render;
            if (!ReadNumber(root, "motionBlurScale", render.MotionBlurScale, error) ||
                !ReadNumber(root, "filmGrainScale", render.FilmGrainScale, error) ||
                !ReadNumber(root, "bloomScale", render.BloomScale, error) ||
                !ReadNumber(root, "vignetteScale", render.VignetteScale, error) ||
                !ReadNumber(root, "flashReduction", render.FlashReduction, error) ||
                !ReadNumber(root, "contrastGain", render.ContrastGain, error) ||
                !ReadOutline(root.FindMember("outline"), render.Outline, error) ||
                !ReadColorVision(root.FindMember("colorVision"), render, error) ||
                !ReadNumber(root, "fovScale", next.FovScale, error) ||
                !ReadNumber(root, "shakeScale", next.ShakeScale, error) ||
                !ReadNumber(root, "speedEffectsScale", next.SpeedEffectsScale, error) ||
                !ReadNumber(root, "uiScale", next.UiScale, error))
            {
                return false;
            }

            const auto theme = root.FindMember("promptTheme");
            if (theme.IsValid())
            {
                const auto& name = theme.AsString();
                if (name == "highContrast")
                {
                    next.PromptTheme = EPromptTheme::HighContrast;
                }
                else if (name != "default")
                {
                    error = "promptTheme には「default」または「highContrast」を指定してください。";
                    return false;
                }
            }
            out = SanitizeAccessibilitySettings(next);
            error.clear();
            return true;
        }

        const char* OutlineModeName(AccessibilityOutlineMode mode)
        {
            switch (mode)
            {
            case AccessibilityOutlineMode::Subtle:
                return "subtle";
            case AccessibilityOutlineMode::Strong:
                return "strong";
            default:
                return "off";
            }
        }

        const char* ColorVisionModeName(AccessibilityColorVisionMode mode)
        {
            switch (mode)
            {
            case AccessibilityColorVisionMode::Protan:
                return "protan";
            case AccessibilityColorVisionMode::Deutan:
                return "deutan";
            case AccessibilityColorVisionMode::Tritan:
                return "tritan";
            default:
                return "none";
            }
        }
    } // namespace

    Gameplay::FollowCameraAccessibility ToFollowCameraAccessibility(const AccessibilitySettings& value)
    {
        return Gameplay::SanitizeFollowCameraAccessibility({value.FovScale, value.ShakeScale, value.SpeedEffectsScale});
    }

    AccessibilitySettings SanitizeAccessibilitySettings(const AccessibilitySettings& value)
    {
        AccessibilitySettings result;
        result.Render = Core::Rendering::SanitizeAccessibilityRenderSettings(value.Render);
        const auto camera = ToFollowCameraAccessibility(value);
        result.FovScale = camera.FovScale;
        result.ShakeScale = camera.ShakeScale;
        result.SpeedEffectsScale = camera.SpeedEffectsScale;
        if (std::isfinite(value.UiScale))
        {
            result.UiScale = std::clamp(value.UiScale, Core::UI::kUiScaleMin, Core::UI::kUiScaleMax);
        }
        if (value.PromptTheme == EPromptTheme::HighContrast)
        {
            result.PromptTheme = EPromptTheme::HighContrast;
        }
        return result;
    }

    bool ParseAccessibilitySettingsJson(const String& json, AccessibilitySettings& out, String& error)
    {
        JsonDocument document;
        if (!JsonDocument::TryParse(json, document))
        {
            error = "アクセシビリティ設定を JSON として読み取れません。";
            return false;
        }
        return ReadSettingsObject(document.GetRoot(), out, error);
    }

    String WriteAccessibilitySettingsJson(const AccessibilitySettings& value)
    {
        const auto settings = SanitizeAccessibilitySettings(value);
        const auto& render = settings.Render;
        JsonWriter writer;
        writer.BeginObject();
        writer.WriteNumber("motionBlurScale", render.MotionBlurScale);
        writer.WriteNumber("filmGrainScale", render.FilmGrainScale);
        writer.WriteNumber("bloomScale", render.BloomScale);
        writer.WriteNumber("vignetteScale", render.VignetteScale);
        writer.WriteNumber("flashReduction", render.FlashReduction);
        writer.WriteNumber("contrastGain", render.ContrastGain);
        writer.BeginObject("outline");
        writer.WriteString("mode", OutlineModeName(render.Outline.Mode));
        writer.WriteNumber("strength", render.Outline.Strength);
        writer.WriteNumber("widthPx", render.Outline.WidthPx);
        writer.WriteBool("occludedVisible", render.Outline.bOccludedVisible);
        writer.EndObject();
        writer.BeginObject("colorVision");
        writer.WriteString("mode", ColorVisionModeName(render.ColorVisionMode));
        writer.WriteNumber("strength", render.ColorVisionStrength);
        writer.EndObject();
        writer.WriteNumber("fovScale", settings.FovScale);
        writer.WriteNumber("shakeScale", settings.ShakeScale);
        writer.WriteNumber("speedEffectsScale", settings.SpeedEffectsScale);
        writer.WriteNumber("uiScale", settings.UiScale);
        writer.WriteString("promptTheme", settings.PromptTheme == EPromptTheme::HighContrast ? "highContrast" : "default");
        writer.EndObject();
        return writer.ToString();
    }

    AccessibilitySettings ReadAccessibilitySettings(const Core::Save::UserSettings& settings)
    {
        AccessibilitySettings result;
        if (!settings.AccessibilityJson.empty())
        {
            String error;
            ParseAccessibilitySettingsJson(settings.AccessibilityJson, result, error);
        }
        return result;
    }

    void WriteAccessibilitySettings(Core::Save::UserSettings& settings, const AccessibilitySettings& value)
    {
        settings.AccessibilityJson = WriteAccessibilitySettingsJson(value);
    }

    bool LoadAccessibilitySettingsFile(const String& path, AccessibilitySettings& out, String& error)
    {
        Core::Container::VariableArray<uint8_t> bytes;
        const auto read = Core::Platform::ReadFileBytes(path, bytes);
        if (!read.bSuccess)
        {
            error = read.Message;
            return false;
        }
        JsonDocument document;
        if (!JsonDocument::TryParseUtf8(bytes, document))
        {
            error = "アクセシビリティ設定のファイルを UTF-8 の JSON として読み取れません。";
            return false;
        }
        return ReadSettingsObject(document.GetRoot(), out, error);
    }
} // namespace Game::Settings

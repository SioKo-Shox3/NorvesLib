// GameThread でアクセシビリティ設定を描画、UI、追従カメラに反映する。
#include "Settings/AccessibilityController.h"

#include "Engine/Engine.h"
#include "Gameplay/Camera/FollowCameraComponent.h"
#include "Logging/LogMacros.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Rendering/RenderWorld.h"
#include "Save/SettingsStore.h"
#include "Settings/AccessibilitySettings.h"
#include "UI/UiSystem.h"

namespace Game::Settings
{
    namespace Core = NorvesLib::Core;
    using Core::Container::String;

    namespace
    {
        // GameThread でのみ読み書きする。起動時のファイル指定で適用値と保存値が異なることがある。
        struct AccessibilityControllerState
        {
            AccessibilitySettings Applied;
            AccessibilitySettings Saved;
        };

        AccessibilityControllerState s_State;

        AccessibilitySettings MergeChangedFields(const AccessibilitySettings& target,
                                                  const AccessibilitySettings& before,
                                                  const AccessibilitySettings& after)
        {
            auto result = target;
            const auto copyChanged = [](auto& field, auto previous, auto next)
            {
                if (previous != next)
                {
                    field = next;
                }
            };

            copyChanged(result.Render.MotionBlurScale, before.Render.MotionBlurScale, after.Render.MotionBlurScale);
            copyChanged(result.Render.FilmGrainScale, before.Render.FilmGrainScale, after.Render.FilmGrainScale);
            copyChanged(result.Render.BloomScale, before.Render.BloomScale, after.Render.BloomScale);
            copyChanged(result.Render.VignetteScale, before.Render.VignetteScale, after.Render.VignetteScale);
            copyChanged(result.Render.FlashReduction, before.Render.FlashReduction, after.Render.FlashReduction);
            copyChanged(result.Render.ContrastGain, before.Render.ContrastGain, after.Render.ContrastGain);

            copyChanged(result.Render.Outline.Mode, before.Render.Outline.Mode, after.Render.Outline.Mode);
            copyChanged(result.Render.Outline.Strength, before.Render.Outline.Strength, after.Render.Outline.Strength);
            copyChanged(result.Render.Outline.WidthPx, before.Render.Outline.WidthPx, after.Render.Outline.WidthPx);
            copyChanged(result.Render.Outline.bOccludedVisible, before.Render.Outline.bOccludedVisible,
                        after.Render.Outline.bOccludedVisible);

            copyChanged(result.Render.ColorVisionMode, before.Render.ColorVisionMode, after.Render.ColorVisionMode);
            copyChanged(result.Render.ColorVisionStrength, before.Render.ColorVisionStrength,
                        after.Render.ColorVisionStrength);

            copyChanged(result.FovScale, before.FovScale, after.FovScale);
            copyChanged(result.ShakeScale, before.ShakeScale, after.ShakeScale);
            copyChanged(result.SpeedEffectsScale, before.SpeedEffectsScale, after.SpeedEffectsScale);
            copyChanged(result.UiScale, before.UiScale, after.UiScale);
            copyChanged(result.PromptTheme, before.PromptTheme, after.PromptTheme);
            return result;
        }

        void PushToEngine(const AccessibilitySettings& value, bool bApplyUiScale)
        {
            auto* engine = Core::Engine::GEngine;
            if (!engine)
            {
                return;
            }

            engine->GetRenderWorld().SetAccessibilityRenderSettings(value.Render);
            if (bApplyUiScale)
            {
                engine->GetUiSystem().SetUserScale(value.UiScale);
            }

            const auto cameraSettings = ToFollowCameraAccessibility(value);
            for (auto* entity : engine->GetWorld().GetRootEntities())
            {
                if (auto* camera = entity->GetComponent<Game::Gameplay::FollowCameraComponent>())
                {
                    camera->SetAccessibility(cameraSettings);
                }
            }
        }
    } // namespace

    void ApplyAccessibilitySettings(const AccessibilitySettings& value)
    {
        s_State.Applied = SanitizeAccessibilitySettings(value);
        PushToEngine(s_State.Applied, true);
    }

    const AccessibilitySettings& GetAppliedAccessibilitySettings()
    {
        return s_State.Applied;
    }

    void ApplyAccessibilityFromUserSettings(const Core::Save::UserSettings& settings)
    {
        const auto next = ReadAccessibilitySettings(settings);
        if (next == s_State.Saved)
        {
            return;
        }

        const auto before = s_State.Saved;
        s_State.Saved = next;
        s_State.Applied = MergeChangedFields(s_State.Applied, before, next);
        PushToEngine(s_State.Applied, next.UiScale != before.UiScale);
    }

    bool CommitAccessibilitySettings(Core::Save::SettingsStore* store, const AccessibilitySettings& edited)
    {
        const auto value = SanitizeAccessibilitySettings(edited);
        if (value == s_State.Applied)
        {
            return false;
        }

        const auto before = s_State.Applied;
        s_State.Applied = value;
        PushToEngine(value, value.UiScale != before.UiScale);
        if (!store)
        {
            return false;
        }

        // ファイルから適用した値のうち、画面で変更していない項目は保存しない。
        const auto saved = ReadAccessibilitySettings(store->Get());
        const auto nextSaved = MergeChangedFields(saved, before, value);
        if (nextSaved == saved)
        {
            return false;
        }

        auto settings = store->Get();
        WriteAccessibilitySettings(settings, nextSaved);
        if (!store->Set(settings))
        {
            return false;
        }
        s_State.Saved = nextSaved;
        return true;
    }

    void InstallAccessibilitySettings(Core::Save::SettingsStore* store, const String& overridePath)
    {
        UninstallAccessibilitySettings(store);
        s_State.Saved = store ? ReadAccessibilitySettings(store->Get()) : AccessibilitySettings{};

        auto value = s_State.Saved;
        String error;
        [[maybe_unused]] const char* source = "defaults";
        if (!overridePath.empty() && LoadAccessibilitySettingsFile(overridePath, value, error))
        {
            source = "file";
        }
        else
        {
            if (!overridePath.empty())
            {
                LOG_WARNING_F("--accessibility のファイルを読み込めません。path=%s reason=%s",
                              overridePath.c_str(), error.c_str());
            }
            if (store)
            {
                // 既定値を保存していた場合と読み取りに失敗した場合をログで区別する。
                const auto& json = store->Get().AccessibilityJson;
                if (!json.empty() &&
                    (value != AccessibilitySettings{} || ParseAccessibilitySettingsJson(json, value, error)))
                {
                    source = "settings";
                }
            }
        }

        if (store)
        {
            store->OnValueChanged().Add(&ApplyAccessibilityFromUserSettings);
        }

        ApplyAccessibilitySettings(value);
        LOG_INFO_F("アクセシビリティ設定を適用しました。source=%s motionBlurScale=%.3f filmGrainScale=%.3f "
                   "bloomScale=%.3f vignetteScale=%.3f flashReduction=%.3f contrastGain=%.3f "
                   "fovScale=%.3f shakeScale=%.3f speedEffectsScale=%.3f uiScale=%.3f",
                   source, value.Render.MotionBlurScale, value.Render.FilmGrainScale, value.Render.BloomScale,
                   value.Render.VignetteScale, value.Render.FlashReduction, value.Render.ContrastGain,
                   value.FovScale, value.ShakeScale, value.SpeedEffectsScale, value.UiScale);
    }

    void UninstallAccessibilitySettings(Core::Save::SettingsStore* store)
    {
        if (store)
        {
            store->OnValueChanged().Remove(&ApplyAccessibilityFromUserSettings);
        }
        s_State = {};
    }
} // namespace Game::Settings

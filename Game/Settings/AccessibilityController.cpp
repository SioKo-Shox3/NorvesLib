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

    void ApplyAccessibilitySettings(const AccessibilitySettings& value)
    {
        auto* engine = Core::Engine::GEngine;
        if (!engine)
        {
            return;
        }

        engine->GetRenderWorld().SetAccessibilityRenderSettings(value.Render);
        engine->GetUiSystem().SetUserScale(value.UiScale);

        const auto cameraSettings = ToFollowCameraAccessibility(value);
        for (auto* entity : engine->GetWorld().GetRootEntities())
        {
            if (auto* camera = entity->GetComponent<Game::Gameplay::FollowCameraComponent>())
            {
                camera->SetAccessibility(cameraSettings);
            }
        }
    }

    void ApplyAccessibilityFromUserSettings(const Core::Save::UserSettings& settings)
    {
        ApplyAccessibilitySettings(ReadAccessibilitySettings(settings));
    }

    void InstallAccessibilitySettings(Core::Save::SettingsStore* store, const String& overridePath)
    {
        UninstallAccessibilitySettings(store);

        AccessibilitySettings value;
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
                // 起動時は読み取りの成否で保存値と既定値をログに区別して記録する。
                const auto& json = store->Get().AccessibilityJson;
                if (!json.empty() && ParseAccessibilitySettingsJson(json, value, error))
                {
                    source = "settings";
                }
                store->OnValueChanged().Add(&ApplyAccessibilityFromUserSettings);
            }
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
    }
} // namespace Game::Settings

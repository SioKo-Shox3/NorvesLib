// 利用者のアクセシビリティ設定と、保存データやファイルとの変換を定義する。
#pragma once

#include "Container/String.h"
#include "Gameplay/Camera/FollowCameraProfile.h"
#include "Rendering/AccessibilityRenderSettings.h"
#include <cstdint>

namespace NorvesLib::Core::Save
{
    struct UserSettings;
}

namespace Game::Settings
{
    /// 操作案内の配色。
    enum class EPromptTheme : uint8_t
    {
        Default,
        HighContrast
    };

    /// 描画、カメラ、UI のアクセシビリティ設定。既定では作品の見た目を変えない。
    /// 見本は `Assets/Config/accessibility_*.example.json`。輪郭の欄は輪郭のパスが入るまで効かない。
    struct AccessibilitySettings
    {
        NorvesLib::Core::Rendering::AccessibilityRenderSettings Render;
        float FovScale = 1.0f;           // 基準の視野角に掛ける倍率（0.75〜1.5）。
        float ShakeScale = 1.0f;         // カメラの揺れに掛ける倍率（0〜1）。
        float SpeedEffectsScale = 1.0f;  // 速度に応じた演出に掛ける倍率（0〜1）。
        float UiScale = 1.0f;            // UI の利用者倍率（kUiScaleMin〜kUiScaleMax）。
        EPromptTheme PromptTheme = EPromptTheme::Default;

        bool operator==(const AccessibilitySettings&) const = default;
    };

    /// 非有限の値と未定義の列挙値は既定に戻し、有限の値は各項目の範囲に収める。
    AccessibilitySettings SanitizeAccessibilitySettings(const AccessibilitySettings& value);

    /// 省略した項目には既定値を使い、未知のキーは無視する。失敗時は out を変えずに理由を返す。
    bool ParseAccessibilitySettingsJson(const NorvesLib::Core::Container::String& json, AccessibilitySettings& out,
                                        NorvesLib::Core::Container::String& error);

    /// 全項目を範囲に収め、改行や字下げのない JSON オブジェクトにする。
    NorvesLib::Core::Container::String WriteAccessibilitySettingsJson(const AccessibilitySettings& value);

    /// 未保存の場合や保存内容を読めない場合は既定の設定を返す。
    AccessibilitySettings ReadAccessibilitySettings(const NorvesLib::Core::Save::UserSettings& settings);

    /// 保存データのアクセシビリティ設定だけを更新する。
    void WriteAccessibilitySettings(NorvesLib::Core::Save::UserSettings& settings, const AccessibilitySettings& value);

    /// 遊びのカメラに渡す倍率を各項目の範囲に収めて返す。
    Game::Gameplay::FollowCameraAccessibility ToFollowCameraAccessibility(const AccessibilitySettings& value);

    /// UTF-8 の JSON ファイルを読み込む。失敗時は out を変えずに理由を返す。
    bool LoadAccessibilitySettingsFile(const NorvesLib::Core::Container::String& path, AccessibilitySettings& out,
                                       NorvesLib::Core::Container::String& error);
} // namespace Game::Settings

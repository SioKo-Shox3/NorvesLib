// 起動時と設定変更時にアクセシビリティ設定を反映する関数を宣言する。
#pragma once

#include "Container/String.h"

namespace NorvesLib::Core::Save
{
    class SettingsStore;
    struct UserSettings;
}

namespace Game::Settings
{
    struct AccessibilitySettings;

    /// GameThread 専用。描画、UI の利用者倍率、ルート Entity の追従カメラに反映する。
    /// GEngine がなければ何もしない。PromptTheme は操作案内が配色を使うまで保存のみとする。
    void ApplyAccessibilitySettings(const AccessibilitySettings& value);

    /// 設定の変更通知を受け、保存値を読み直して反映する。
    void ApplyAccessibilityFromUserSettings(const NorvesLib::Core::Save::UserSettings& settings);

    /// 起動時に指定ファイルを読めた場合は、その値を保存せずに使い、変更通知も受け取らない。
    /// 未指定か読み込み失敗なら保存値を反映して変更通知を登録する。store がなければ既定値を使う。
    void InstallAccessibilitySettings(NorvesLib::Core::Save::SettingsStore* store,
                                      const NorvesLib::Core::Container::String& overridePath);

    /// 終了時に変更通知の登録を外す。store がなければ何もしない。
    void UninstallAccessibilitySettings(NorvesLib::Core::Save::SettingsStore* store);
} // namespace Game::Settings

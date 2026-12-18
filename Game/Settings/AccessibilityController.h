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

    /// GameThread 専用。各項目を有効な範囲に収めて保持し、エンジンがあれば描画、UI、追従カメラに反映する。
    void ApplyAccessibilitySettings(const AccessibilitySettings& value);

    /// GameThread 専用。設定画面の表示と追従カメラの初期化に使う、現在の適用値を返す。
    /// InstallAccessibilitySettings の前と UninstallAccessibilitySettings の後は既定値を返す。
    const AccessibilitySettings& GetAppliedAccessibilitySettings();

    /// GameThread 専用。保存値の変更通知を受け、前回から変わった項目だけを適用値に取り込む。
    void ApplyAccessibilityFromUserSettings(const NorvesLib::Core::Save::UserSettings& settings);

    /// GameThread 専用。設定画面で変更した項目をすぐに適用し、保存先があればその項目だけを書き込む。
    /// 保存の値が書き換わったときだけ true を返す。UI の倍率は呼ぶ側が UiSystem へ先に当ててもよい。
    bool CommitAccessibilitySettings(NorvesLib::Core::Save::SettingsStore* store, const AccessibilitySettings& edited);

    /// GameThread 専用。起動時に指定ファイルを読めた場合はその値を保存せずに使い、ほかの場合は保存値か既定値を使う。
    /// 保存先があれば、ファイルの指定にかかわらず変更通知を登録する。
    void InstallAccessibilitySettings(NorvesLib::Core::Save::SettingsStore* store,
                                      const NorvesLib::Core::Container::String& overridePath);

    /// GameThread 専用。変更通知の登録を外し、保存先の有無にかかわらず保持している設定を既定値に戻す。
    void UninstallAccessibilitySettings(NorvesLib::Core::Save::SettingsStore* store);
} // namespace Game::Settings

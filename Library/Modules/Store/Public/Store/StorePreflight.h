// ストアの起動前の確認と、結果に応じた起動の方針を定義する。
#pragma once

#include "Boot/BootConfig.h"

namespace NorvesLib::Modules::Store
{
    /**
     * @brief 開発時の確認の省略、ストア経由の再起動、初期化失敗の順に起動の可否を判定する。
     * @details --no-store は Debug と RelWithDebInfo でのみ有効で、Release では無視する。
     */
    [[nodiscard]] Core::Boot::PreflightResult DecidePreflight(bool bRestartRequested, bool bInitSucceeded,
                                                              bool bSkipRequested, bool bDevelopmentBuild);

    /** @brief 起動引数に --no-store が含まれるかをビルド構成にかかわらず返す。 */
    [[nodiscard]] bool HasNoStoreArgument(const Core::Boot::BootConfig& config);

    /**
     * @brief Game が BootConfig::PreflightCheck に指定する、ストアの起動前の確認処理。
     * @details 頒布先の実装を追加するときは、確認を省略しない場合にここで再起動の要否を問い合わせ、
     *          再起動が不要ならストアを初期化する。
     */
    Core::Boot::PreflightOutcome RunStorePreflight(const Core::Boot::BootConfig& config);
}

// ストアサービスをエンジンに登録し、利用するためのインターフェースを定義する。
#pragma once

#include "Store/IStoreService.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::Store
{
    struct StoreModuleOptions
    {
        // オーバーレイが開いている間、Dialog を理由に World を止める。
        bool bPauseWorldWhileOverlayActive = true;
        // アセットのルートから実績の対応表までの相対パス。
        Core::Container::AnsiString AchievementTablePath = "Data/Store/achievements.json";
    };

    /** @brief ModuleRegistry の管理下でストアサービスを初期化、更新、終了する。 */
    class IStoreModule : public Core::Module::IModule
    {
    public:
        /**
         * @brief いつ呼んでも有効なサービスの参照を返す。
         * @details モジュールの Initialize 前と Shutdown 後は、未初期化の予備のサービスを返す。
         *          この間、実績の解除、統計の設定、保存の要求は InvalidState を返す。
         *          Initialize や Shutdown をまたいで参照を保持せず、呼び出し後に取得し直すこと。
         */
        [[nodiscard]] virtual IStoreService& GetStoreService() = 0;
    };

    /** @brief 未登録のストアモジュールを作る。 */
    [[nodiscard]] Core::Container::TUniquePtr<IStoreModule> CreateStoreModule(const StoreModuleOptions& options = {});

    /** @brief ストアモジュールを登録する。登録済みなら既存のモジュールを返す。 */
    IStoreModule* RegisterStoreModule(Core::Module::ModuleRegistry& registry, const StoreModuleOptions& options = {});

    /** @brief 登録済みのストアモジュールを返す。未登録なら nullptr を返す。 */
    IStoreModule* FindStoreModule(Core::Module::ModuleRegistry& registry);
}

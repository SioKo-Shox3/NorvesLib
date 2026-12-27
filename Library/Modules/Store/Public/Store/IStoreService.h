// 頒布先に共通の実績、統計、オーバーレイの操作を定義する。
#pragma once

#include "Store/StoreAchievementTable.h"
#include "Store/StoreTypes.h"
#include "Container/PointerTypes.h"
#include "Delegate/MulticastDelegate.h"

namespace NorvesLib::Modules::Store
{
    /** @brief ストアのサービス。生成、操作、通知、破棄はすべて GameThread 専用。 */
    class IStoreService
    {
    public:
        /** @brief 使用中のサービスを停止して破棄する。 */
        virtual ~IStoreService() = default;

        /** @brief 初期状態を通知せずに取り込む。初期化済みなら何もせず Success を返す。 */
        virtual StoreResult Initialize() = 0;

        /** @brief 開いていたオーバーレイの終了を通知し、未送信の要求と解除記録を捨てて停止する。停止済みなら何もしない。 */
        virtual void Shutdown() = 0;

        /** @brief 初期化が成功してから停止するまで true を返す。 */
        virtual bool IsInitialized() const = 0;

        /** @brief コールバックを処理し、保存要求をまとめて一度送り、オーバーレイの開閉を通知する。未初期化なら何もしない。 */
        virtual void Tick(float deltaSeconds) = 0;

        /**
         * @brief 内部 ID から API 名を引いて実績を解除し、保存を予約する。同じセッションで解除済みなら何もせず成功する。
         * @details 未初期化なら InvalidState、空の ID なら InvalidArgument、未登録なら NotFound、解除に失敗したら BackendError を返す。
         */
        virtual StoreResult UnlockAchievement(Core::Container::StringView internalId) = 0;

        /** @brief 整数の統計値を設定する。未初期化なら InvalidState、空の ID なら InvalidArgument、設定に失敗したら BackendError を返す。 */
        virtual StoreResult SetStat(Core::Container::StringView id, int32_t value) = 0;

        /** @brief 浮動小数の統計値を設定する。未初期化なら InvalidState、空の ID なら InvalidArgument、設定に失敗したら BackendError を返す。 */
        virtual StoreResult SetStat(Core::Container::StringView id, float value) = 0;

        /** @brief 次の Tick での保存を予約する。複数の要求は一度にまとめる。未初期化なら InvalidState を返す。 */
        virtual StoreResult StoreStats() = 0;

        /** @brief 最後に取得したオーバーレイの開閉状態を返す。開いていれば true、未初期化なら false。 */
        virtual bool IsOverlayActive() const = 0;

        /** @brief ストアが指定した言語を返す。指定がない場合と未初期化の場合は空文字列を返す。 */
        virtual Core::Container::String GetLanguage() const = 0;

        /** @brief 初期化の前後を問わずバックエンド名を返す。バックエンドがなければ "none" を返す。 */
        virtual const char* GetBackendName() const = 0;

        /** @brief オーバーレイが開いたときに true、閉じたときに false を通知するデリゲートを返す。 */
        virtual Core::MulticastDelegate<bool>& OnOverlayActiveChanged() = 0;
    };

    /** @brief GameThread で、外部ストアに接続せずに使える未初期化のサービスを作る。 */
    [[nodiscard]] Core::Container::TUniquePtr<IStoreService> CreateNullStoreService(StoreAchievementTable table = {});
}

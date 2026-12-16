#pragma once

#include <cstdint>

#include "Application/CursorMode.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "GameMode/IStateMachine.h"

namespace NorvesLib::Core::Application
{

    enum class ECloseRequestResponse : uint8_t
    {
        AllowExit = 0, ///< 終了コード 0 で終了する。
        Defer,         ///< 実行を続け、確認後にゲームがエンジンの RequestExit を呼ぶ。
    };

    /**
     * @brief アプリケーションライフサイクルイベントハンドラ インターフェース
     *
     * ゲーム側でこのインターフェースを実装し、アプリケーションの
     * 各種イベント（起動、更新、終了など）を受け取ります。
     */
    class IApplicationHandler
    {
    public:
        virtual ~IApplicationHandler() = default;

        // ========== ライフサイクルイベント ==========

        /**
         * @brief アプリケーション起動前に呼ばれる（最初期設定）
         * @param args コマンドライン引数
         * @return 初期化を継続する場合true
         */
        virtual bool OnPreInitialize(const Container::VariableArray<Container::String> &args) = 0;

        /**
         * @brief アプリケーション起動時に呼ばれる
         * @return 初期化成功時true
         */
        virtual bool OnInitialize() = 0;

        /**
         * @brief アプリケーション起動完了後に呼ばれる
         */
        virtual void OnPostInitialize() = 0;

        /**
         * @brief 毎フレーム呼ばれる更新処理
         * @param deltaTime 前フレームからの経過時間（秒）
         */
        virtual void OnUpdate(float deltaTime) = 0;

        // 配送済みだがsimulation側でまだconsumeしていないasset eventもsettle待ちに含める。
        virtual bool HasPendingAssetConsumers() const
        {
            return false;
        }

        // WorldとModuleの物理後更新の後、描画同期の前。シミュレーション停止中は呼ばない。
        virtual void OnLateUpdate(float deltaTime)
        {
            (void)deltaTime;
        }

        /**
         * @brief シミュレーション更新を進めてよいか
         *
         * false の間は当該フレームでシミュレーション更新（GameMode・World/Module LateTick・OnLateUpdateを含む）を
         * 進めない（OnUpdate・描画は継続）。既定実装は ApplicationHandlerBase が true を
         * 返す。
         * @return シミュレーションを進める場合 true
         */
        virtual bool ShouldAdvanceSimulation() const = 0;

        /**
         * @brief 描画前に呼ばれる
         */
        virtual void OnPreRender() = 0;

        /**
         * @brief 描画後に呼ばれる
         */
        virtual void OnPostRender() = 0;

        /**
         * @brief アプリケーション終了前に呼ばれる
         */
        virtual void OnPreShutdown() = 0;

        /**
         * @brief アプリケーション終了時に呼ばれる
         */
        virtual void OnShutdown() = 0;

        // ========== フォーカス・サスペンドイベント ==========

        /**
         * @brief アプリケーションがフォーカスを得たとき
         */
        virtual void OnFocusGained() = 0;

        /**
         * @brief アプリケーションがフォーカスを失ったとき
         */
        virtual void OnFocusLost() = 0;

        /**
         * @brief 窓の × ボタンや Alt+F4 で閉じる要求が届くと、GameThread でプラットフォームのメッセージを処理した後に呼ばれる。
         *
         * Defer を返してからエンジンで設定した秒数以内に再び閉じる要求が届くと、
         * ゲームが応答せず確認画面を表示できない場合に備え、確認を待たずに終了する。
         * --exit-after-frames などによる自動終了はこの問い合わせを通らない。
         * @return 既定は ECloseRequestResponse::AllowExit。
         */
        virtual ECloseRequestResponse OnCloseRequested()
        {
            return ECloseRequestResponse::AllowExit;
        }

        /**
         * @brief 窓へ適用する直前にカーソルのモードを差し替える。
         * GameThread から毎フレーム呼ばれる。既定では入力文脈が要求したモードを返す。
         */
        virtual ECursorMode ResolveCursorMode(ECursorMode requested) const
        {
            return requested;
        }

        /**
         * @brief アプリケーションがサスペンドされるとき（モバイル等）
         */
        virtual void OnSuspend() = 0;

        /**
         * @brief アプリケーションがレジュームされるとき
         */
        virtual void OnResume() = 0;

        // ========== GameModeへのアクセス ==========

        /**
         * @brief 初期GameModeステートマシンを作成して返す
         * @return GameModeステートマシンへのユニークポインタ
         */
        virtual Container::TUniquePtr<GameMode::IStateMachine> CreateGameModeStateMachine() = 0;
    };

} // namespace NorvesLib::Core::Application

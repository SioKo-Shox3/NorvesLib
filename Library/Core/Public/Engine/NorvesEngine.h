// filepath: c:\Users\<user>\Documents\NorvesLib\Library\Core\Public\Engine\NorvesEngine.h
#pragma once

#include "IEngine.h"
#include "Engine/SkeletalAssetSession.h"
#include "Container/Containers.h"
#include "Thread/Atomic.h"
#include "Object/ResourceRegistry.h"
#include "Engine/AssetRegistry.h"
#include "Asset/AssetManifest.h"
#include "Platform/RuntimePaths.h"
#include "Scripting/ScriptRuntime.h"
#include "Save/GameStateStore.h"
#include "Save/SaveService.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/Screen.h"
#include "Rendering/RenderingCoordinator.h"
#include "Rendering/RenderThread.h"
#include "Rendering/DebugDrawQueue.h"
#include "Rendering/RayTracingSceneSubsystem.h"
#include "Rendering/QualityManager.h"

namespace NorvesLib::Core
{

    /**
     * @brief Norvesゲームエンジンの実装クラス
     *
     * IEngineインターフェースを実装し、Norvesエンジンの中心的な機能を提供します。
     *
     * サブシステム:
     * - ResourceRegistry: リソース管理（参照カウント方式）
     * - GameStateStore: ゲーム状態の台帳
     * - SaveService: セーブ要求と読み書きの管理
     * - Screen: 最終描画出力先
     * - RenderingCoordinator: 描画フロー管理
     * - RenderThread: レンダースレッド管理
     *
     * 描画フロー:
     * 1. SceneViewがProxyを収集・カリング・バッチング
     * 2. DrawCommandを生成
     * 3. ViewportごとにDrawCommandを実行
     * 4. Viewportの結果をViewに合成
     * 5. 複数Viewの結果をScreenに合成
     * 6. Screenをウィンドウにプレゼント
     */
    class NorvesEngine : public IEngine
    {
    public:
        /**
         * @brief コンストラクタ
         */
        NorvesEngine();

        /**
         * @brief デストラクタ
         */
        ~NorvesEngine() override;

        /**
         * @brief エンジンの初期化
         *
         * @return 初期化に成功した場合はtrue、失敗した場合はfalse
         */
        bool Initialize() override;

        /**
         * @brief エンジンの更新
         *
         * @param deltaTime 前フレームからの経過時間（秒）
         */
        void Update(float deltaTime) override;

        /**
         * @brief エンジンのシャットダウン
         */
        void Shutdown() override;

        /**
         * @brief エンジンが実行中かどうか
         *
         * @return 実行中の場合はtrue、そうでない場合はfalse
         */
        bool IsRunning() const override;

        /**
         * @brief エンジンの実行を停止する
         */
        void Stop() override;

        /**
         * @brief エンジンのバージョンを取得
         *
         * @return バージョン文字列
         */
        const NorvesLib::Core::Container::String &GetVersion() const;

        // ========================================
        // サブシステムアクセス
        // ========================================

        /**
         * @brief リソースレジストリを取得
         * @return リソースレジストリへの参照
         */
        ResourceRegistry &GetResourceRegistry() { return m_ResourceRegistry; }

        /**
         * @brief リソースレジストリを取得（const版）
         * @return リソースレジストリへのconst参照
         */
        const ResourceRegistry &GetResourceRegistry() const { return m_ResourceRegistry; }

        /**
         * @brief アセットレジストリを取得
         * @return アセットレジストリへの参照
         */
        AssetRegistry &GetAssetRegistry() { return m_AssetRegistry; }

        /**
         * @brief アセットレジストリを取得（const版）
         * @return アセットレジストリへのconst参照
         */
        const AssetRegistry &GetAssetRegistry() const { return m_AssetRegistry; }

        /**
         * @brief Screenを取得
         * @return Screenへの参照
         */
        Rendering::Screen &GetScreen() { return m_RenderingCoordinator.GetScreen(); }

        /**
         * @brief Screenを取得（const版）
         * @return Screenへのconst参照
         */
        const Rendering::Screen &GetScreen() const { return m_RenderingCoordinator.GetScreen(); }

        /**
         * @brief レンダリングコーディネーターを取得
         * @return レンダリングコーディネーターへの参照
         */
        Rendering::RenderingCoordinator &GetRenderingCoordinator() { return m_RenderingCoordinator; }

        /**
         * @brief レンダリングコーディネーターを取得（const版）
         * @return レンダリングコーディネーターへのconst参照
         */
        const Rendering::RenderingCoordinator &GetRenderingCoordinator() const { return m_RenderingCoordinator; }

        /**
         * @brief レンダースレッドを取得
         * @return レンダースレッドへの参照
         */
        Rendering::RenderThread &GetRenderThread() { return m_RenderThread; }

        /**
         * @brief レンダースレッドを取得（const版）
         * @return レンダースレッドへのconst参照
         */
        const Rendering::RenderThread &GetRenderThread() const { return m_RenderThread; }

        /**
         * @brief デバッグ描画キューを取得
         * @return デバッグ描画キューへの参照
         */
        Rendering::DebugDrawQueue& GetDebugDraw() { return m_DebugDraw; }

        /**
         * @brief デバッグ描画キューを取得（const版）
         * @return デバッグ描画キューへのconst参照
         */
        const Rendering::DebugDrawQueue& GetDebugDraw() const { return m_DebugDraw; }

        /**
         * @brief レイトレーシングシーンのサブシステムを取得
         * @return サブシステムへの参照
         */
        Rendering::RayTracingSceneSubsystem& GetRayTracingSceneSubsystem() { return m_RayTracingSceneSubsystem; }
        const Rendering::RayTracingSceneSubsystem& GetRayTracingSceneSubsystem() const { return m_RayTracingSceneSubsystem; }

        /// @brief 描画品質のティアを管理するオブジェクトへの参照を返す。
        Rendering::QualityManager& GetQualityManager() { return m_QualityManager; }

        /// @brief 描画品質のティアを管理するオブジェクトへの const 参照を返す。
        const Rendering::QualityManager& GetQualityManager() const { return m_QualityManager; }

        SkeletalAssetSession& GetSkeletalAssetSession()
        {
            return m_SkeletalAssetSession;
        }
        const SkeletalAssetSession& GetSkeletalAssetSession() const
        {
            return m_SkeletalAssetSession;
        }

        Save::GameStateStore& GetGameStateStore();
        const Save::GameStateStore& GetGameStateStore() const;
        Save::SaveService& GetSaveService();
        const Save::SaveService& GetSaveService() const;

        /** @brief 起動時に決まったカメラの深度の規約を取得する */
        Rendering::DepthConventionMode GetDepthConventionMode() const;
        /** @brief 描画の初期化より前に 1 回だけ呼び、その後は規約を変更しない */
        void SetDepthConventionMode(Rendering::DepthConventionMode mode);

        ScriptRuntime& GetScriptRuntime();
        const ScriptRuntime& GetScriptRuntime() const;

        /** @brief 資産・シェーダー・cook の出力・ユーザーデータの場所を取得する(起動前は開発の既定) */
        const Platform::RuntimePaths& GetRuntimePaths() const;
        /** @brief 起動時に描画・資産の初期化より前に 1 回だけ呼び、その後は読むだけにする */
        void SetRuntimePaths(const Platform::RuntimePaths& paths);

        /** @brief クック済みの資産が読めないときに元のファイルで代用するかどうかの設定を取得する */
        const Asset::AssetFallbackPolicy& GetAssetFallbackPolicy() const;
        /** @brief 起動時にワーカーの起動と資産の読み込みより前に 1 回だけ呼び、その後は読むだけにする */
        void SetAssetFallbackPolicy(const Asset::AssetFallbackPolicy& policy);

    private:
        // ほかのサブシステムの構築中に読まれても構築済みであるよう先頭に置く。
        Platform::RuntimePaths m_RuntimePaths = Platform::RuntimePaths::CreateDevelopmentDefaults(); ///< 実行時の場所
        Asset::AssetFallbackPolicy m_AssetFallbackPolicy = Asset::GetDefaultAssetFallbackPolicy();
        Rendering::DepthConventionMode m_DepthConventionMode = Rendering::DepthConventionMode::Reversed;
        Thread::Atomic<bool> m_isRunning;             ///< エンジンが実行中かどうか
        NorvesLib::Core::Container::String m_version; ///< エンジンのバージョン
        uint64_t m_FrameCounter = 0;                  ///< AssetRegistry更新用フレーム番号

        // サブシステム（GEngineと寿命が一致）
        ResourceRegistry m_ResourceRegistry;                    ///< リソース管理
        SkeletalAssetSession m_SkeletalAssetSession;            ///< application ownerの骨格session
        AssetRegistry m_AssetRegistry;                          ///< アセット（ファイル）管理
        Save::GameStateStore m_GameStateStore;                  ///< ゲーム状態の台帳
        Save::SaveService m_SaveService;                        ///< セーブ要求の管理
        ScriptRuntime m_ScriptRuntime;                            ///< AngelScript runtime
        Rendering::RenderingCoordinator m_RenderingCoordinator; ///< 描画フロー管理
        Rendering::RenderThread m_RenderThread;                 ///< レンダースレッド
        Rendering::DebugDrawQueue m_DebugDraw;                  ///< デバッグ描画キュー
        Rendering::RayTracingSceneSubsystem m_RayTracingSceneSubsystem; ///< レイトレーシングシーン管理
        Rendering::QualityManager m_QualityManager;             ///< 描画品質のティア
    };

    /**
     * @brief グローバルエンジンインスタンス
     *
     * アプリケーション全体で共有されるNorvesEngineのグローバルインスタンス
     */
    extern NorvesEngine GEngine;

} // namespace NorvesLib::Core

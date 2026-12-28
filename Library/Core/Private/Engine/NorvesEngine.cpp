// filepath: c:\Users\<user>\Documents\NorvesLib\Library\Core\Private\Engine\NorvesEngine.cpp
#include "Engine/NorvesEngine.h"
#include "Component/ScriptComponent.h"
#include "Logging/LogMacros.h"

using namespace NorvesLib::Core::Container;

namespace NorvesLib::Core
{

    // グローバルエンジンインスタンスの定義
    NorvesEngine GEngine;

    NorvesEngine::NorvesEngine()
        : m_isRunning(false), m_version(String("1.0.0")), m_FrameCounter(0)
    {
        (void)Component::ScriptComponent::StaticClass();
        // コンストラクタで初期化する処理を追加
        LOG_INFO_F("NorvesEngine created. Version: %s", m_version.c_str());
    }

    NorvesEngine::~NorvesEngine()
    { // エンジンが正しく終了しているか確認
        if (m_isRunning)
        {
            LOG_WARNING("Engine is still running during destruction. Shutting down...");
            Shutdown();
        }

        LOG_INFO("NorvesEngine destroyed");
    }

    bool NorvesEngine::Initialize()
    {
        if (m_isRunning)
        {
            LOG_WARNING("Engine is already running");
            return false;
        }

        LOG_INFO("Initializing NorvesEngine...");

        // サブシステムの初期化

        // 1. ResourceRegistryの初期化
        if (!m_ResourceRegistry.Initialize())
        {
            LOG_ERROR("Failed to initialize ResourceRegistry");
            return false;
        }

        // 2. AssetRegistryの初期化
        if (!m_AssetRegistry.InitializeSubsystem())
        {
            LOG_ERROR("Failed to initialize AssetRegistry");
            m_ResourceRegistry.Shutdown();
            return false;
        }

        // TODO: RenderingCoordinatorの初期化
        // - RHI初期化後に行う
        // - Screenの作成
        // - RenderThreadの開始

        // TODO: 追加サブシステムの初期化
        // - 入力システムの初期化
        // - オーディオシステムの初期化
        // - 物理演算システムの初期化

        m_isRunning = true;
        m_FrameCounter = 0;
        LOG_INFO("NorvesEngine initialized successfully");

        return true;
    }

    void NorvesEngine::Update(float deltaTime)
    {
        if (!m_isRunning)
        {
            return;
        }

        // サブシステムの更新
        // - 入力の更新
        // - シーンの更新
        // - 物理演算の更新
        // - オーディオの更新

        // リソースのガベージコレクション（定期的に実行）
        m_ResourceRegistry.CollectGarbage();

        // アセットレジストリの更新（GC、非同期ロード完了チェック等）
        m_AssetRegistry.Update(m_FrameCounter++);

        // レンダリングフレームの処理
        if (m_RenderingCoordinator.IsInitialized())
        {
            m_RenderingCoordinator.BeginFrame();
            m_RenderingCoordinator.CollectScene();
            m_RenderingCoordinator.GenerateDrawCommands();
            Rendering::FramePacket* packet = m_RenderingCoordinator.EndFrame();
            m_RenderingCoordinator.RenderFrame(packet);
            m_RenderingCoordinator.ReleasePacket(packet);
        }
    }

    void NorvesEngine::Shutdown()
    {
        if (!m_isRunning)
        {
            LOG_WARNING("Engine is not running");
            return;
        }

        LOG_INFO("Shutting down NorvesEngine...");

        // サブシステムのシャットダウン（初期化と逆順）

        // RenderThreadの停止
        if (m_RenderThread.IsRunning())
        {
            m_RenderThread.Stop();
        }
        m_RenderThread.Shutdown();

        // RenderingCoordinatorのシャットダウン
        m_RenderingCoordinator.Shutdown();

        // TODO: 追加サブシステムのシャットダウン
        // - 物理演算システムのシャットダウン
        // - オーディオシステムのシャットダウン
        // - 入力システムのシャットダウン

        // AssetRegistryのシャットダウン
        m_AssetRegistry.ShutdownSubsystem();

        // ResourceRegistryのシャットダウン（最後に行う）
        m_ResourceRegistry.Shutdown();

        m_isRunning = false;
        LOG_INFO("NorvesEngine shutdown complete");
    }

    bool NorvesEngine::IsRunning() const
    {
        return m_isRunning;
    }

    void NorvesEngine::Stop()
    {
        if (m_isRunning)
        {
            LOG_INFO("Stopping NorvesEngine...");
            m_isRunning = false;
        }
    }

    const String &NorvesEngine::GetVersion() const
    {
        return m_version;
    }

    Save::GameStateStore& NorvesEngine::GetGameStateStore()
    {
        return m_GameStateStore;
    }

    const Save::GameStateStore& NorvesEngine::GetGameStateStore() const
    {
        return m_GameStateStore;
    }

    Save::SaveService& NorvesEngine::GetSaveService()
    {
        return m_SaveService;
    }

    const Save::SaveService& NorvesEngine::GetSaveService() const
    {
        return m_SaveService;
    }

    Rendering::DepthConventionMode NorvesEngine::GetDepthConventionMode() const
    {
        return m_DepthConventionMode;
    }

    void NorvesEngine::SetDepthConventionMode(Rendering::DepthConventionMode mode)
    {
        m_DepthConventionMode = mode;
    }

    ScriptRuntime& NorvesEngine::GetScriptRuntime()
    {
        return m_ScriptRuntime;
    }

    const ScriptRuntime& NorvesEngine::GetScriptRuntime() const
    {
        return m_ScriptRuntime;
    }

    const Platform::RuntimePaths& NorvesEngine::GetRuntimePaths() const
    {
        return m_RuntimePaths;
    }

    void NorvesEngine::SetRuntimePaths(const Platform::RuntimePaths& paths)
    {
        m_RuntimePaths = paths;
    }

    const Asset::AssetFallbackPolicy& NorvesEngine::GetAssetFallbackPolicy() const
    {
        return m_AssetFallbackPolicy;
    }

    void NorvesEngine::SetAssetFallbackPolicy(const Asset::AssetFallbackPolicy& policy)
    {
        m_AssetFallbackPolicy = policy;
    }

} // namespace NorvesLib::Core

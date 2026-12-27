#pragma once

#include "Asset/DerivedDataCache.h"
#include "Container/PointerTypes.h"
#include "Debug/EngineChecks.h"
#include "Debug/StartupProfile.h"
#include "Engine/DeterministicCapture.h"
#include "Engine/DisplaySettings.h"
#include "Engine/FatalErrorInfo.h"
#include "Engine/TimeSystem.h"
#include "Random/RandomStreamRegistry.h"
#include "Engine/SimulationPauseState.h"
#include "Engine/FixedStepFrameTiming.h"
#include "GameMode/IStateMachine.h"
#include "Application/IApplication.h"
#include "Application/IWindow.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Component/WorldFieldInteractorComponent.h"
#include "Scatter/ScatterSystem.h"
#include "Object/World.h"
#include "Scene/SceneQuery.h"
#include "Scene/SurfaceRegistry.h"
#include "Scene/AcousticTransmission.h"
#include "Scene/TerrainSurfaceProvider.h"
#include "Text/StringTable.h"
#include "Input/InputSystem.h"
#include "Input/IInputDevice.h"
#include "Input/HapticsService.h"
#include "Container/VariableArray.h"
#include "Input/InputRouter.h"
#include "Input/InputMapper.h"
#include "Debug/TuningRegistry.h"
#include "Input/InputRebindCaptureManager.h"
#include "Input/InputDebugOverlayController.h"
#include "Particle/ParticleSystem.h"
#include "UI/UiSystem.h"
#include "Environment/EnvironmentSystem.h"
#include "Streaming/StreamingSystem.h"
#include "Vegetation/Vegetation.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"
#include <exception>

namespace NorvesLib::Core::Application
{
    class IApplicationHandler;
}

namespace NorvesLib::Core
{
    class FontAtlas;
}

namespace NorvesLib::Core::Engine
{

    /**
     * @brief エンジンクラス
     *
     * アプリケーション動作において必ず確保される機能の実体をまとめたクラス。
     * ロジックは持たず、各種サブシステムへの参照を保持するデータコンテナとして機能します。
     *
     * グローバルインスタンス GEngine を通じてアクセスします。
     */
    class Engine
    {
    public:
        // コンストラクタで InputSystem へ Router を配線する（Engine.cpp）。
        Engine();
        ~Engine();

        // コピー・ムーブ禁止
        Engine(const Engine &) = delete;
        Engine &operator=(const Engine &) = delete;
        Engine(Engine &&) = delete;
        Engine &operator=(Engine &&) = delete;

        // ========== プラットフォームアプリケーション ==========

        /**
         * @brief プラットフォーム固有のアプリケーションを設定
         */
        void SetPlatformApp(Container::TUniquePtr<NorvesLib::IApplication> app)
        {
            m_PlatformApp = std::move(app);
        }

        /**
         * @brief プラットフォーム固有のアプリケーションを取得
         */
        NorvesLib::IApplication *GetPlatformApp() const
        {
            return m_PlatformApp.get();
        }

        // ========== アプリケーションハンドラ ==========

        /**
         * @brief アプリケーションハンドラを設定
         */
        void SetApplicationHandler(Container::TSharedPtr<Application::IApplicationHandler> handler)
        {
            m_Handler = handler;
        }

        /**
         * @brief アプリケーションハンドラを取得
         */
        Application::IApplicationHandler *GetApplicationHandler() const
        {
            return m_Handler.get();
        }

        /**
         * @brief アプリケーションハンドラを共有ポインタとして取得
         */
        Container::TSharedPtr<Application::IApplicationHandler> GetApplicationHandlerShared() const
        {
            return m_Handler;
        }

        // ========== GameModeステートマシン ==========

        /**
         * @brief GameModeステートマシンを設定
         * @param stateMachine ステートマシンへのユニークポインタ
         */
        void SetGameModeStateMachine(Container::TUniquePtr<GameMode::IStateMachine> stateMachine)
        {
            m_GameModeStateMachine = std::move(stateMachine);
        }

        /**
         * @brief GameModeステートマシンを更新
         * @param deltaTime フレーム間隔（秒）
         */
        void UpdateGameModeStateMachine(float deltaTime)
        {
            if (m_GameModeStateMachine)
            {
                m_GameModeStateMachine->Update(deltaTime);
            }
        }

        /**
         * @brief GameModeステートマシンを取得
         * @return ステートマシンへのポインタ
         */
        GameMode::IStateMachine *GetGameModeStateMachine() const
        {
            return m_GameModeStateMachine.get();
        }

        /**
         * @brief GameModeステートマシンを型安全に取得
         * @tparam T ステートマシンの具象型
         * @return ステートマシンへのポインタ
         */
        template <typename T>
        T *GetGameModeStateMachineAs() const
        {
            return static_cast<T *>(m_GameModeStateMachine.get());
        }

        // ========== メインウィンドウ ==========

        /**
         * @brief メインウィンドウを設定
         */
        void SetMainWindow(Container::TSharedPtr<NorvesLib::IWindow> window)
        {
            m_MainWindow = window;
        }

        /**
         * @brief メインウィンドウを取得
         */
        NorvesLib::IWindow *GetMainWindow() const
        {
            return m_MainWindow.get();
        }

        /**
         * @brief メインウィンドウを共有ポインタとして取得
         */
        Container::TSharedPtr<NorvesLib::IWindow> GetMainWindowShared() const
        {
            return m_MainWindow;
        }

        /**
         * @brief 表示設定を主窓に適用する。GameThread だけから呼ぶ。
         *
         * Sanitize で値を有効範囲に収め、表示方式とモニターを主窓に反映する。
         * 設定のモニター名が空なら、比較と移動には一覧から得た主モニターの名前を使う。設定は空のまま保つ。
         * ウィンドウ表示では、モニター名、補正後の要求寸法、作業領域、DPI が前回の有効な記録と
         * すべて一致するときは寸法の適用を省く。寸法を適用するときは先に窓を指定のモニターへ移す。
         * 作業領域か DPI だけが変わった場合は最大化を解かず、元に戻したときの位置と大きさを更新する。
         * モニターを一覧から特定できないときは、設定の名前、空の作業領域、DPI 0 を使う。
         * ボーダレスで起動したときや、ボーダレスで別のモニターへ移動したときは記録を無効にする。
         * ボーダレスへの切り替えと同時に移動した場合や、寸法を適用するための移動または寸法の設定に失敗した場合も同様。
         * ボーダレスではモニター全体を使い、指定した大きさはウィンドウ表示に戻すときのために保持する。
         * 窓の操作後に取得したクライアント領域の実寸を VSync・RenderScale・HDR とともに RenderWorld へ渡す。
         * 同じフレームの BeginFrame でスワップチェーンと描画の大きさにまとめて反映する。同じ値なら作り直さない。
         * 通常時と背面時のフレームレート上限とフォーカス喪失時の消音は、値だけを保持する。
         * @return 窓の操作が一つでも失敗したら値を保持したまま false を返す。それ以外は true を返す。
         *         主窓がないときも VSync と RenderScale を RenderWorld へ渡し、設定を保持して true を返す。
         */
        bool ApplyDisplaySettings(const DisplaySettings& settings);

        /// 最後に受け付けた表示設定の要求を Sanitize で補正した値を返す。起動時は補正した起動設定を返す。
        /// 窓の操作に失敗した項目は次の ApplyDisplaySettings で再試行する。
        /// 利用者がドラッグで窓を移動したり、大きさを変えたりしても、この値には反映しない。
        const DisplaySettings& GetDisplaySettings() const;

        /// 主窓で HDR を選べるか、使用中か、どの輝度を使うかを返す。
        const DisplayHdrStatus& GetDisplayHdrStatus() const { return m_DisplayHdrStatus; }

        /// 窓を動かさずに表示先を再照会し、次の BeginFrame へ変更を渡す。GameThread 専用。
        void RefreshDisplayHdr();

        /// 主窓の作成前に、今回の起動で ImGui のデバッグ表示を使うか指定する。
        void SetImGuiDebugEnabled(bool enabled) { m_bImGuiDebugEnabled = enabled; }

        // ========== 実行状態 ==========

        /**
         * @brief 実行中フラグを設定
         */
        void SetRunning(bool bRunning)
        {
            m_bIsRunning = bRunning;
        }

        /**
         * @brief 実行中かどうかを取得
         */
        bool IsRunning() const
        {
            return m_bIsRunning;
        }

        /**
         * @brief 終了コードを設定
         */
        void SetExitCode(int exitCode)
        {
            uint64_t expectedState = m_ExitState.Load(std::memory_order_acquire);
            while (!DecodeExitRequested(expectedState))
            {
                const uint64_t desiredState = EncodeExitState(false, exitCode);
                if (m_ExitState.CompareExchangeWeak(expectedState,
                                                    desiredState,
                                                    std::memory_order_release,
                                                    std::memory_order_acquire))
                {
                    return;
                }
            }
            // 終了要求後は first-writer-wins の終了コードを変更しない。
        }

        /**
         * @brief 終了コードを取得
         */
        int GetExitCode() const
        {
            const uint64_t exitState = m_ExitState.Load(std::memory_order_acquire);
            return DecodeExitCode(exitState);
        }

        // ========== フレーム情報 ==========

        const FixedStepFrameTiming& GetFixedStepFrameTiming() const
        {
            return m_FixedStepFrameTiming;
        }

        /**
         * @brief デルタタイムを設定
         */
        void SetDeltaTime(float deltaTime)
        {
            m_DeltaTime = deltaTime;
        }

        /**
         * @brief デルタタイムを取得
         */
        float GetDeltaTime() const
        {
            return m_DeltaTime;
        }

        /**
         * @brief 決定的な撮影（--capture-deterministic）の状態を取得
         */
        DeterministicCapture &GetDeterministicCapture()
        {
            return m_DeterministicCapture;
        }

        const DeterministicCapture &GetDeterministicCapture() const
        {
            return m_DeterministicCapture;
        }

        /**
         * @brief 開発ビルドの検査（--engine-checks）の窓口を取得（GameThread 専用）
         */
        NorvesLib::Debug::EngineChecks &GetEngineChecks()
        {
            return m_EngineChecks;
        }

        /**
         * @brief フレームカウントをインクリメント
         */
        void IncrementFrameCount()
        {
            ++m_FrameCount;
        }

        /**
         * @brief フレームカウントを取得
         */
        uint64_t GetFrameCount() const
        {
            return m_FrameCount;
        }

        // ========== 終了要求 ==========

        /**
         * @brief 終了要求を発行
         * @param exitCode 終了コード
         */
        void RequestExit(int exitCode = 0)
        {
            uint64_t expectedState = m_ExitState.Load(std::memory_order_acquire);
            while (!DecodeExitRequested(expectedState))
            {
                const uint64_t desiredState = EncodeExitState(true, exitCode);
                if (m_ExitState.CompareExchangeWeak(expectedState,
                                                    desiredState,
                                                    std::memory_order_release,
                                                    std::memory_order_acquire))
                {
                    return;
                }
            }
        }

        /**
         * @brief 終了要求があるかどうか
         */
        bool IsExitRequested() const
        {
            const uint64_t exitState = m_ExitState.Load(std::memory_order_acquire);
            return DecodeExitRequested(exitState);
        }

        /// @brief 最初の致命的エラーを記録し、終了コード 1 で終了を要求する。
        /// @return GameThread または RenderThread からの報告で、最初の 1 件を記録したときだけ true。
        bool ReportFatalError(const std::exception* exception, const char* fallbackMessage) noexcept;

        /// @brief 最初の致命的エラーの記録があれば outInfo に写し、true を返す。
        bool TryGetFatalErrorInfo(FatalErrorInfo& outInfo) const;

        /// @brief GPU へのアップロード直前に段の名前を固定長の領域へ写す。
        void NoteGpuUploadAsset(const char* name);

        NorvesLib::Debug::StartupProfile& GetStartupProfile()
        {
            return m_StartupProfile;
        }

        /** @brief 描画の初期化から終了まで利用できる派生データのキャッシュを返す。 */
        Asset::DerivedDataCache& GetDerivedDataCache()
        {
            return m_DerivedDataCache;
        }

        // ========== レンダリングシステム ==========

        /**
         * @brief レンダリングワールドを取得
         * @return RenderWorldへの参照
         */
        Rendering::RenderWorld &GetRenderWorld()
        {
            return m_RenderWorld;
        }

        /**
         * @brief レンダリングリソースを取得
         */
        Rendering::RenderResources &GetRenderResources()
        {
            return m_RenderWorld.GetRenderResources();
        }

        void SetDefaultFontAtlas(Container::TSharedPtr<FontAtlas> atlas)
        {
            m_DefaultFontAtlas = std::move(atlas);
        }

        Container::TSharedPtr<FontAtlas> GetDefaultFontAtlas() const
        {
            return m_DefaultFontAtlas;
        }

        void ResetDefaultFontAtlas()
        {
            m_DefaultFontAtlas.reset();
        }

        // ========== ゲームワールド ==========

        /**
         * @brief ゲームワールドを取得
         * @return Worldへの参照
         */
        World &GetWorld()
        {
            return m_World;
        }

        /**
         * @brief ゲームワールドを取得（const版）
         */
        const World &GetWorld() const
        {
            return m_World;
        }

        Component::WorldFieldInteractorGatherer& GetWorldFieldInteractorGatherer()
        {
            return m_WorldFieldInteractorGatherer;
        }

        void UpdateWorldFieldInteractors();

        Rendering::Terrain::TerrainSystem& GetTerrainSystem()
        {
            return m_TerrainSystem;
        }

        const Rendering::Terrain::TerrainSystem& GetTerrainSystem() const
        {
            return m_TerrainSystem;
        }

        Scatter::ScatterSystem& GetScatterSystem()
        {
            return m_ScatterSystem;
        }

        const Scatter::ScatterSystem& GetScatterSystem() const
        {
            return m_ScatterSystem;
        }

        Particle::ParticleSystem& GetParticleSystem()
        {
            return m_ParticleSystem;
        }

        const Particle::ParticleSystem& GetParticleSystem() const
        {
            return m_ParticleSystem;
        }

        UI::UiSystem& GetUiSystem()
        {
            return m_UiSystem;
        }

        const UI::UiSystem& GetUiSystem() const
        {
            return m_UiSystem;
        }

        // GameThread の気象の正本を取得する。
        Environment::EnvironmentSystem& GetEnvironment()
        {
            return m_EnvironmentSystem;
        }

        const Environment::EnvironmentSystem& GetEnvironment() const
        {
            return m_EnvironmentSystem;
        }

        /// セルのストリーミングを管理する。GameThread で使用する。
        Streaming::StreamingSystem& GetStreamingSystem()
        {
            return m_StreamingSystem;
        }

        /// セルのストリーミングを参照する。GameThread で使用する。
        const Streaming::StreamingSystem& GetStreamingSystem() const
        {
            return m_StreamingSystem;
        }

        Vegetation::Vegetation& GetVegetation()
        {
            return m_Vegetation;
        }

        const Vegetation::Vegetation& GetVegetation() const
        {
            return m_Vegetation;
        }

        /**
         * @brief シーン空間検索を取得
         * @return SceneQueryへの参照
         */
        Scene::SceneQuery &GetSceneQuery()
        {
            return m_SceneQuery;
        }

        /**
         * @brief シーン空間検索を取得（const版）
         */
        const Scene::SceneQuery &GetSceneQuery() const
        {
            return m_SceneQuery;
        }

        /**
         * @brief 表面の語彙の登録簿を取得
         */
        Scene::SurfaceRegistry &GetSurfaceRegistry()
        {
            return m_SurfaceRegistry;
        }

        /**
         * @brief 表面の語彙の登録簿を取得（const版）
         */
        const Scene::SurfaceRegistry &GetSurfaceRegistry() const
        {
            return m_SurfaceRegistry;
        }

        /**
         * @brief 地形の表面の provider を取得
         */
        Scene::TerrainSurfaceProvider &GetTerrainSurfaceProvider()
        {
            return m_TerrainSurfaceProvider;
        }

        /**
         * @brief 地形の表面の provider を取得（const版）
         */
        const Scene::TerrainSurfaceProvider &GetTerrainSurfaceProvider() const
        {
            return m_TerrainSurfaceProvider;
        }

        /**
         * @brief 音の通りにくさの評価器を取得（GameThread 専用）
         */
        Scene::AcousticTransmissionEvaluator &GetAcoustics()
        {
            return m_Acoustics;
        }

        /**
         * @brief 音の通りにくさの評価器を取得（const版、GameThread 専用）
         */
        const Scene::AcousticTransmissionEvaluator &GetAcoustics() const
        {
            return m_Acoustics;
        }

        /**
         * @brief 言語ごとの文字列表を取得
         */
        StringTable &GetStringTable()
        {
            return m_StringTable;
        }

        /**
         * @brief 言語ごとの文字列表を取得（const版）
         */
        const StringTable &GetStringTable() const
        {
            return m_StringTable;
        }

        // ========== 入力システム ==========

        /**
         * @brief 入力システムを取得
         * @return InputSystemへの参照
         */
        Input::InputSystem &GetInputSystem()
        {
            return m_InputSystem;
        }

        /**
         * @brief 入力システムを取得（const版）
         */
        const Input::InputSystem &GetInputSystem() const
        {
            return m_InputSystem;
        }

        // ========== 入力ルーター ==========

        /**
         * @brief 入力ルーターを取得
         * @return InputRouterへの参照
         */
        Input::InputRouter &GetInputRouter()
        {
            return m_InputRouter;
        }

        /**
         * @brief 入力ルーターを取得（const版）
         */
        const Input::InputRouter &GetInputRouter() const
        {
            return m_InputRouter;
        }
        TimeSystem& GetTimeSystem()
        {
            return m_TimeSystem;
        }
        const TimeSystem& GetTimeSystem() const
        {
            return m_TimeSystem;
        }
        // 用途別の乱数ストリーム。GameThread 専用。
        NorvesLib::Random::RandomStreamRegistry& GetRandomStreams()
        {
            return m_RandomStreams;
        }
        const NorvesLib::Random::RandomStreamRegistry& GetRandomStreams() const
        {
            return m_RandomStreams;
        }
        SimulationPauseState& GetSimulationPauseState()
        {
            return m_SimulationPauseState;
        }
        const SimulationPauseState& GetSimulationPauseState() const
        {
            return m_SimulationPauseState;
        }
        Input::InputMapper& GetInputMapper() { return m_InputMapper; }
        const Input::InputMapper& GetInputMapper() const { return m_InputMapper; }
        NorvesLib::Debug::TuningRegistry& GetTuningRegistry() { return m_TuningRegistry; }
        const NorvesLib::Debug::TuningRegistry& GetTuningRegistry() const { return m_TuningRegistry; }
        Input::InputDebugOverlayController& GetInputDebugOverlay() { return m_InputDebugOverlay; }
        const Input::InputDebugOverlayController& GetInputDebugOverlay() const { return m_InputDebugOverlay; }
        Input::InputRebindCaptureManager& GetInputRebindCapture() { return m_InputRebindCapture; }
        const Input::InputRebindCaptureManager& GetInputRebindCapture() const { return m_InputRebindCapture; }

        // 全操作はGameThread・input配送外。callbackから再入/Engine破棄しない。
        // Addは未開始時だけ。失敗時も引数の所有権は呼出側へ戻さない。
        bool AddInputDevice(Container::TUniquePtr<Input::IInputDevice> device);
        bool HasGamepadInputDevice() const noexcept;
        bool InitializeInputDevices();
        bool PollInputDevices(double unscaledTimeSeconds);
        bool SetInputDevicesFocused(bool focused) noexcept;
        /// 入力機器と振動には devicesFocused、入力の評価には inputFocused を適用する。
        bool SetInputDevicesFocused(bool devicesFocused, bool inputFocused) noexcept;
        bool CanUpdateInputDeviceFocus() const noexcept
        {
            return !m_bInputDevicesBusy && !m_HapticsService.IsBusy();
        }
        // 全deviceを逆順停止。失敗したdeviceは次回Shutdownで再試行し、再開始を拒否する。
        bool ShutdownInputDevices() noexcept;
        bool AreInputDevicesInitialized() const noexcept { return m_bInputDevicesStarted; }
        // 効果設定/Play/Stopはserviceへ。Engine所有時のfocus/pauseは下記owner APIを使う。
        Input::HapticsService& GetHapticsService() noexcept { return m_HapticsService; }
        const Input::HapticsService& GetHapticsService() const noexcept { return m_HapticsService; }
        bool SetHapticsPaused(bool paused) noexcept;
        bool UpdateHaptics(double unscaledDeltaSeconds) noexcept;
        bool FlushHaptics() noexcept;

    private:
        friend class ApplicationProcessor;

        /// 起動設定を補正して保持する。窓は動かさない。
        /// 主窓がウィンドウ表示なら、補正後の要求寸法と起動時のモニター名、作業領域、DPI を記録する。
        /// ボーダレスで起動したときは寸法の記録を無効にする。
        void SetStartupDisplaySettings(const DisplaySettings& settings);

        void SetStartupHdrOverride(DisplayHdrMode mode)
        {
            m_HdrModeOverride = mode;
            m_bHasHdrModeOverride = true;
        }

        DisplayHdrMode GetRequestedHdrMode() const
        {
            return m_bHasHdrModeOverride ? m_HdrModeOverride : m_DisplaySettings.HdrMode;
        }

        Rendering::HdrPresentationSettings PrepareStartupHdrPresentation();
        void RefreshDisplayHdrInternal(bool bRetryOnly);

        struct WindowedSizeRequest
        {
            char MonitorDeviceName[MonitorDeviceNameCapacity]{};
            ClientSize RequestedSize{}; // 作業領域に合わせて縮める前の寸法
            DisplayRect WorkRect{};
            uint32_t Dpi = 0;

            bool operator==(const WindowedSizeRequest& other) const;
        };

        struct WindowedSizeRecord
        {
            bool bValid = false;
            WindowedSizeRequest Request;
        };

        // 一度取得したモニター一覧を使って設定を補正し、窓の配置と寸法の判定に使う値を返す。
        static WindowedSizeRequest SanitizeForWindow(DisplaySettings& settings, const NorvesLib::IWindow* window);

        FixedStepFrameTiming m_FixedStepFrameTiming;
        class HapticsDeviceOutput;
        bool FlushHapticsInternal() noexcept;
        bool StopInputDevicesInternal() noexcept;
        bool HasPendingInputDeviceShutdown() const noexcept;
        struct InputDeviceEntry
        {
            Container::TUniquePtr<Input::IInputDevice> Device;
            bool bGamepadProvider = false;
            bool bNeedsShutdown = false;
        };
        static constexpr uint64_t ExitRequestedMask = uint64_t{1} << 63;
        static constexpr uint64_t ExitCodeMask = 0xFFFFFFFFull;

        static constexpr uint64_t EncodeExitState(bool bRequested, int exitCode)
        {
            const uint64_t requestedBits = bRequested ? ExitRequestedMask : 0;
            const uint64_t exitCodeBits = static_cast<uint32_t>(static_cast<int32_t>(exitCode));
            return requestedBits | exitCodeBits;
        }

        static constexpr bool DecodeExitRequested(uint64_t exitState)
        {
            return (exitState & ExitRequestedMask) != 0;
        }

        static constexpr int DecodeExitCode(uint64_t exitState)
        {
            return static_cast<int>(static_cast<int32_t>(static_cast<uint32_t>(exitState & ExitCodeMask)));
        }

        // サブシステムへの参照
        Container::TUniquePtr<NorvesLib::IApplication> m_PlatformApp;
        Container::TSharedPtr<Application::IApplicationHandler> m_Handler;
        Container::TUniquePtr<GameMode::IStateMachine> m_GameModeStateMachine;
        Container::TSharedPtr<NorvesLib::IWindow> m_MainWindow;
        // 補正後の設定。主モニターを表す空の名前はそのまま保持する。
        DisplaySettings m_DisplaySettings;
        // 起動引数とデバッグ表示の指定は、保存する表示設定に含めない。
        DisplayHdrMode m_HdrModeOverride = DisplayHdrMode::Off;
        bool m_bHasHdrModeOverride = false;
        bool m_bImGuiDebugEnabled = false;
        DisplayHdrStatus m_DisplayHdrStatus;
        Rendering::HdrPresentationSettings m_LastHdrPresentation;
        bool m_bHdrSurfaceRetryPending = false;
#if NORVES_ENABLE_LOGGING
        bool m_bHdrStatusLogged = false;
        bool m_bLastOsHdrEnabled = false;
        bool m_bImGuiHdrReasonLogged = false;
#endif
        // 起動時または移動に成功したときの表示先。空の指定は一覧があれば主モニターの名前に直す。
        char m_AppliedWindowMonitor[MonitorDeviceNameCapacity]{};
        // 操作に失敗したら、値に差がなくても次の適用でモニターへの移動とボーダレス表示の再適用を行う。
        bool m_bRetryWindowPlacement = false;
        // ウィンドウ表示で最後に適用した要求を、起動時も含めて記録する。
        // ボーダレスで起動したときや、ボーダレスで別のモニターへ移ったときは無効。
        // ウィンドウ表示で寸法を適用する際に、モニターへの移動か寸法の設定に失敗しても無効。
        WindowedSizeRecord m_AppliedWindowedSize;

        // RenderThread の停止まで致命的エラーとアップロードの記録を保持する。
        mutable Thread::Mutex m_FatalErrorMutex;
        bool m_bHasFatalErrorInfo = false;
        FatalErrorInfo m_FatalErrorInfo;
        char m_LastGpuUploadAsset[128]{};

        // 描画の終了まで起動の記録を保持するため、先に破棄される m_RenderWorld より前に置く。
        NorvesLib::Debug::StartupProfile m_StartupProfile;

        // 描画の終了後にキャッシュを破棄するため、m_RenderWorld より前に置く。
        Asset::DerivedDataCache m_DerivedDataCache;

        // レンダリングシステム（GEngine配下で実体保持）
        Rendering::RenderWorld m_RenderWorld;
        Container::TSharedPtr<FontAtlas> m_DefaultFontAtlas;

        // m_World より前に宣言し、World の破棄で Component が登録を解除するまで生かす。
        // 破棄順を保つため、この順序を変えない。
        Rendering::Terrain::TerrainSystem m_TerrainSystem;
        Scatter::ScatterSystem m_ScatterSystem;
        Component::WorldFieldInteractorGatherer m_WorldFieldInteractorGatherer;

        // ゲームワールド（GEngine配下で実体保持）
        World m_World;

        Particle::ParticleSystem m_ParticleSystem;
        /// GameThread で更新し、Canvas に板を渡す UI。
        UI::UiSystem m_UiSystem;
        // GameThread の気象の正本。
        Environment::EnvironmentSystem m_EnvironmentSystem;
        Streaming::StreamingSystem m_StreamingSystem;
        Vegetation::Vegetation m_Vegetation;
        TimeSystem m_TimeSystem;
        NorvesLib::Random::RandomStreamRegistry m_RandomStreams;
        SimulationPauseState m_SimulationPauseState;

        // シーン空間検索（GEngine配下で実体保持）
        Scene::SceneQuery m_SceneQuery;
        // 表面の語彙の登録簿（GEngine 配下で実体保持）
        Scene::SurfaceRegistry m_SurfaceRegistry;
        // 地形の層と草の密度から表面を返す provider（SceneQuery が借りる）。参照する系より後に宣言する。
        Scene::TerrainSurfaceProvider m_TerrainSurfaceProvider;
        Scene::VegetationSurfaceProvider m_VegetationSurfaceProvider;
        // 音の通りにくさの評価器（GEngine 配下で実体保持。GameThread 専用）。
        // SceneQuery・表面の登録簿・草・地形・気象を借りるので、それらより後に宣言して先に破棄する。
        Scene::AcousticTransmissionEvaluator m_Acoustics;
        // 言語ごとの文字列表
        StringTable m_StringTable;

        // 入力システム（GEngine配下で実体保持）
        Input::InputSystem m_InputSystem;

        // 入力ルーター（GEngine配下で実体保持・InputSystem からの配送先）
        Input::InputRouter m_InputRouter;
        // 借用先の正本/Routerより後に宣言し、先に破棄する。
        Input::InputMapper m_InputMapper;
        NorvesLib::Debug::TuningRegistry m_TuningRegistry;
        Input::InputDebugOverlayController m_InputDebugOverlay;
        Input::InputRebindCaptureManager m_InputRebindCapture;
        // 入力System/Mapperより先に停止・破棄する。deviceはこれらを長期借用しない。
        Input::HapticsService m_HapticsService;
        Container::VariableArray<InputDeviceEntry> m_InputDevices;
        bool m_bHapticsPaused = false;
        bool m_bInputDevicesStarted = false;
        bool m_bInputDevicesBusy = false;
        bool m_bInputDevicesFocused = true;
        bool m_bInputDevicesHaveTime = false;
        double m_InputDeviceTime = 0;

        // 実行状態
        bool m_bIsRunning = false;
        Thread::Atomic<uint64_t> m_ExitState{EncodeExitState(false, 0)};

        // フレーム情報
        float m_DeltaTime = 0.0f;
        uint64_t m_FrameCount = 0;

        // 決定的な撮影の状態
        DeterministicCapture m_DeterministicCapture;

        // 開発ビルドの検査の窓口
        NorvesLib::Debug::EngineChecks m_EngineChecks;
    };

    /**
     * @brief エンジンのグローバルインスタンス
     *
     * アプリケーション全体で唯一のエンジンインスタンスへのアクセスを提供します。
     * ApplicationProcessorによって初期化・終了されます。
     */
    extern Engine *GEngine;

} // namespace NorvesLib::Core::Engine

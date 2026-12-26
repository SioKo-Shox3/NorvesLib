#pragma once

#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"
#include "RHI/RHITypes.h"
#include "Delegate/Delegate.h"
#include "Engine/DeterministicCapture.h"
#include "Engine/FatalErrorInfo.h"
#include "Rendering/AovExport.h"

#include <cstdint>

namespace NorvesLib { class IWindow; }

namespace NorvesLib::Core::Application
{
    class IApplicationHandler;
}

namespace NorvesLib::Core::Boot
{
    struct BootConfig;
}

namespace NorvesLib::Core::Ecs
{
    class EcsWorld;
    class SystemScheduler;
}

namespace NorvesLib::Core::Input
{
    class InputReplaySession;
}

namespace NorvesLib::Core::Engine
{
    class FixedStepScheduler;
    class FrameClock;
    class FramePacer;
    struct FixedStepAdvanceResult;
    struct FixedStepFrameTiming;
    struct ApplicationFixedStepTestAccess;
    struct ApplicationInputFrameTestAccess;
    struct ApplicationInputFocusTestAccess;
    class Engine;

    /**
     * @brief アプリケーション処理クラス
     *
     * アプリケーションの初期化、メインループ、終了処理など
     * 実際の動作ロジックを担当します。
     *
     * Engineクラス（GEngine）はデータコンテナとして機能し、
     * このクラスがロジックを担当します。
     */
    class ApplicationProcessor
    {
    public:
        ApplicationProcessor();
        ~ApplicationProcessor();

        // コピー・ムーブ禁止
        ApplicationProcessor(const ApplicationProcessor &) = delete;
        ApplicationProcessor &operator=(const ApplicationProcessor &) = delete;
        ApplicationProcessor(ApplicationProcessor &&) = delete;
        ApplicationProcessor &operator=(ApplicationProcessor &&) = delete;

        /**
         * @brief アプリケーションを初期化
         * @param config 起動設定
         * @return 成功時true
         */
        bool Initialize(const Boot::BootConfig &config);

        /**
         * @brief メインループを実行
         * @return 終了コード
         */
        int Run();

        // 現在の固定更新設定（60または120Hz）。
        uint32_t GetFixedUpdateRateHz() const;

        /// ためておける残りの歩数の上限
        static constexpr uint32_t kMaxPendingSimulationSteps = 600;
        /// デバッグのポーズ。真の間は GameMode・World・固定ステップを進めない（GameThread）。偽にしたら残りの歩数を 0 にする。
        /// 開発ビルドだけ効く（Release では何もしない）
        void SetSimulationStepPaused(bool bPaused);
        bool IsSimulationStepPaused() const;
        /// ポーズ中に、続く steps 回の Tick で固定ステップを 1 つずつ進める（今の残りに足す）。
        /// ポーズしていない・steps が 0・足すと上限を超えるなら、残りを変えずに false
        bool RequestSimulationSteps(uint32_t steps);
        /// まだ進めていない歩数
        uint32_t GetPendingSimulationSteps() const;

        /**
         * @brief 固定ステップの累積の余りと固定時計（FixedFrameClock）の端数を 0 にする。
         * 刻みと時計の有効状態、描画に使う累積時刻は変えない。
         * 入力の記録・再生を始めるフレームの Tick より前に GameThread から呼ぶ。
         * 読み込み待ちの間の刻みの違いや端数を記録・再生の 0 番に持ち越さないため。
         */
        void ResetFixedStepRemainder();

        /**
         * @brief フレームの時計の基準を今に合わせ、次のフレームの経過時間を 0 から数える。上限の待ちの予定も数え直す。
         * 最小化からの復元と、窓の移動・大きさの変更のモーダルのループの後に GameThread で呼ぶ。
         * 固定ステップの余りと固定時計は変えない。
         */
        void ResetFrameClock();

        /**
         * @brief 記録したフレームの経過時間（ナノ秒）の列をコピーし、次のフレームから先頭順に再生する。
         * 再生中に呼ぶと列を差し替える。空の列や負の値を含む列は状態を変えずに false を返す。
         */
        bool BeginFrameDeltaReplay(const Container::VariableArray<int64_t>& rawDeltaNanoseconds);

        /// 再生を止め、次のフレームから固定刻みか実測に戻す。
        void EndFrameDeltaReplay();

        /// 最後の値を使ったフレームまで true を返し、次のフレームの時間を決めるときに再生を終える。
        bool IsFrameDeltaReplayActive() const;

        /// このフレームで使った経過時間を上限で丸める前のナノ秒で返す。記録時は毎フレーム読む。
        int64_t GetLastRawFrameDeltaNanoseconds() const;

        /// 再生中は入力の評価（InputSystem・InputMapper・Router・アプリへの通知）だけをフォーカスありとして扱う。
        /// 振動の停止とゲームパッドの基準の取り直しに使うため、機器には実際のウィンドウのフォーカスを渡す。
        /// GameThread でメッセージ処理の外から呼ぶ。
        void SetInputReplayFocusOverride(bool active);

        /**
         * @brief アプリケーションを終了
         */
        void Shutdown();

        /// GEngine を破棄する直前に写した最初の致命的エラーを返す。無ければ false。
        bool TryGetFatalErrorInfo(FatalErrorInfo& outInfo) const;

        /**
         * @brief シングルトンインスタンスを取得
         */
        static ApplicationProcessor &GetInstance();

        /**
         * @brief シングルトンインスタンスを破棄
         */
        static void DestroyInstance();

    private:
        friend struct ApplicationFixedStepTestAccess;
        friend struct ApplicationInputFrameTestAccess;
        friend struct ApplicationInputFocusTestAccess;
        friend struct ApplicationHapticsTestAccess;
        void ConnectInputWindow(Container::TSharedPtr<NorvesLib::IWindow> window);
        void DisconnectInputWindow();
        bool IsInputWindowConnected() const;
        void OnRealWindowInputFocusChanged(bool focused);
        void OnRealWindowMinimizedChanged(bool minimized) noexcept;
        void OnWindowInputFocusChanged(bool focused);
        void ApplyEffectiveInputFocus(bool bWindowFocusChanged);
        void QueueInputDeviceFocus(bool deviceFocused, bool resetOperations, bool notifyRouter = false, bool routerFocused = false);
        bool ApplyPendingInputDeviceFocus();
        void DispatchInputFocusEvents();
        void OnWindowMinimizedChanged(bool minimized) noexcept;
        void DispatchMinimizedEvents();

        enum class ECloseRequestOutcome : uint8_t
        {
            Forced,
            Allowed,
            Deferred,
            Ignored
        };
        ECloseRequestOutcome HandleCloseRequest(Engine* sourceEngine, int64_t requestedAtNanoseconds);
        bool SynchronizeInputCursorMode();

        /**
         * @brief 1フレームの処理を実行
         */
        void Tick();

        bool ReportUnrecordedDeviceLost(const char* message) noexcept;

        /**
         * @brief プラットフォームメッセージを処理
         * @return 続行する場合true、終了要求がある場合false
         */
        bool ProcessPlatformMessages();

        // handlerは呼出元が全フレーム中保持する借用参照。描画/OS処理を含まない。
        FixedStepAdvanceResult TickSimulation(int64_t rawDeltaNanoseconds, float deltaTime,
            bool bAdvanceSimulation, Application::IApplicationHandler* handler);
        void ReportFixedStepDrops(const FixedStepAdvanceResult& result, int64_t rawDeltaNanoseconds);
        void FinishInputReplaySession() noexcept;
        bool BeginInputFrame(int64_t timeNanoseconds);
        bool UpdateInputFrame(int64_t timeNanoseconds, int64_t rawDeltaNanoseconds);
        bool UpdateHapticsFrame(int64_t rawDeltaNanoseconds);
        void TickSimulationAndHaptics(int64_t rawDeltaNanoseconds, float deltaTime,
            Application::IApplicationHandler* handler);
        /// 壁時計の基準時刻を更新し、再生、固定刻み、実測の優先順で経過ナノ秒を返す。
        int64_t AcquireFrameDeltaNanoseconds();
        int64_t CalculateRawDeltaTimeNanoseconds();
        float ClampVariableDeltaTime(int64_t rawDeltaNanoseconds) const;
        FixedStepAdvanceResult AdvanceFixedSimulation(
            int64_t rawDeltaNanoseconds,
            bool bAdvanceSimulation, FixedStepFrameTiming* timing = nullptr);
        /// このフレームで World を進めるか（Bridge が進む・ゲーム内ポーズでない・デバッグのポーズなら歩数が残っている）
        bool ShouldAdvanceWorld(bool bBridgeAdvance) const;
        /// 固定ステップを steps 回走らせる（1 歩: FixedBegin → FixedModulePre → FixedTick → FixedModulePost → FixedEnd）
        void RunFixedSteps(uint64_t steps);
#if NORVES_BUILD_DEVELOPMENT
        /// デバッグのコマ送り: スケジューラの蓄積を通さず固定ステップを 1 回だけ走らせる（余りは変えない）
        FixedStepAdvanceResult AdvanceDebugFixedStep(FixedStepFrameTiming* timing);
#endif

        /// フレームの段（設計 1.7）。1 フレームの中で走る順
        enum class EFrameStage : uint8_t
        {
            PreUpdate,
            PreSimulation,
            PostTick,
            FixedModulePre,
            FixedModulePost,
            PostLateTick,
            PostUpdate,
            Count
        };
        /// フレームの段のスケジューラを、初めて使うときに作る
        void EnsureFrameStages();
        /// フレームの段を 1 つ走らせる。段の GameThreadOnly のシステムは delta と handler をここから受け取る
        void RunFrameStage(EFrameStage stage, float deltaTime, Application::IApplicationHandler* handler);

        /**
         * @brief GEngineを作成・初期化
         * @return 成功時true
         */
        bool CreateEngine();

        /**
         * @brief GEngineを破棄
         */
        void DestroyEngine();

        /**
         * @brief プラットフォームアプリケーションを作成
         * @param config 起動設定
         * @return 成功時true
         */
        bool CreatePlatformApplication(const Boot::BootConfig &config);

        /**
         * @brief メインウィンドウを作成
         * @param config 起動設定
         * @return 成功時true
         */
        bool CreateMainWindow(const Boot::BootConfig &config);

    private:
        // ApplicationProcessor がデバイス寿命を管理。RenderWorld 終了後に解放。
        RHI::DevicePtr m_Device;
        // GEngine の破棄後にランチャーへ渡す最初の致命的エラーと、その写しの有無。
        FatalErrorInfo m_FatalErrorSnapshot;
        bool m_bHasFatalErrorSnapshot = false;
        // 喪失が例外として報告されるのを次のフレームまで待つ。
        bool m_bDeviceLostAwaitingReport = false;
        // 入力の記録・再生と状態の記録。対応する起動引数があるときだけ作る。
        Container::TUniquePtr<Input::InputReplaySession> m_InputReplaySession;
        Container::TSharedPtr<NorvesLib::IWindow> m_InputWindow;
        Delegate<void,bool> m_InputFocusSubscription;
        Delegate<void,bool> m_MinimizedSubscription;
        Container::VariableArray<bool> m_PendingMinimized;
        bool m_bMinimizedQueueOverflow = false;
        bool m_bLastMinimized = false;
        bool m_bFramePacingMinimized = false; // 描画の省略と待ちに使う、直前に見た最小化の状態
        bool m_bDisplayHdrRefreshPending = false;
        bool m_bPauseOnFocusLoss = true;
        bool m_bEverFocused = false;
        bool m_bRealInputFocused = false;
        bool m_bRealMinimized = false;
        bool m_bSimulatedFocusLoss = false;
        bool m_bSimulatedMinimize = false;
        bool m_bFocusLostPause = false;
        bool m_bMinimizedPause = false;
        bool m_bCloseDeferred = false;
        int64_t m_CloseDeferredAtNanoseconds = 0;
        int64_t m_CloseRequestForceExitNanoseconds = 0;
        Engine* m_InputEngine = nullptr; // GEngineとの一致確認用。非所有。
        Container::VariableArray<bool> m_PendingInputFocus;
        bool m_bInputReplayFocusOverride = false;
        bool m_HasWindowInputFocus = false;
        bool m_WindowInputFocused = false;
        // 入力の評価に最後に適用したフォーカス。
        bool m_HasInputFocus = false;
        bool m_InputFocused = false;
        bool m_DispatchingInputFocus = false;
        Engine* m_PendingInputDeviceFocusEngine = nullptr;
        Container::VariableArray<bool> m_PendingRouterInputFocus;
        bool m_HasPendingInputDeviceFocus = false;
        bool m_PendingInputDeviceFocus = false;
        bool m_PendingInputDeviceFocusLoss = false;
        bool m_PendingInputDeviceFocusReset = false;
        bool m_ApplyingInputDeviceFocus = false;
        uint64_t m_PendingInputDeviceFocusSerial = 0;
        bool m_CursorFailureWarned = false;
        bool m_HapticsFailureWarned = false;
        uint64_t m_InputFocusConnectionSerial = 0;
        Container::TUniquePtr<FixedStepScheduler> m_FixedStepScheduler;
#if NORVES_ENABLE_LOGGING || NORVES_ENABLE_STATS
        uint64_t m_FixedStepDroppedTotal = 0;
        int64_t m_FixedStepDropNanosecondsSinceLog = 0;
        bool m_bFixedStepDropLogged = false;
#endif
#if NORVES_BUILD_DEVELOPMENT
        // デバッグのポーズと、ポーズ中に進める残りの歩数（GameThread）
        bool m_bSimulationStepPaused = false;
        uint32_t m_PendingSimulationSteps = 0;
#endif
        // フレームの段（handler・GameMode・粒子・モジュール・スクリプトの前後処理）。World の段とは別のスケジューラに置く。
        // handler の OnUpdate の中のシーンの切り替えなどが World のスケジューラへ系を登録するので、
        // それを World の段の最中（登録を拒む）に呼ばないため。行は持たない
        Container::TUniquePtr<Ecs::EcsWorld> m_FrameStageWorld;
        Container::TUniquePtr<Ecs::SystemScheduler> m_FrameStageScheduler;
        // EFrameStage ごとのスケジューラの段の番号
        uint32_t m_FrameStages[static_cast<size_t>(EFrameStage::Count)] = {};
        // 走っている段へ渡す handler（RunFrameStage の間だけ有効。借用）
        Application::IApplicationHandler* m_FrameStageHandler = nullptr;
        // PreUpdate の handler の更新が失敗して終了を求めたら、このフレームの残りを走らせない
        bool m_bFrameStageAbort = false;
        Container::TUniquePtr<FrameClock> m_FrameClock;
        Container::TUniquePtr<FramePacer> m_FramePacer;
        FixedFrameClock m_FixedFrameClock;
        int64_t m_LastFrameTimeNanoseconds = 0;
        uint64_t m_ExitAfterFrames = 0;         // 0は無効
        uint64_t m_ExitAfterRenderedFrames = 0;
        uint64_t m_SimulateFocusLossFrame = 0;
        uint64_t m_SimulateFocusGainFrame = 0;
        uint64_t m_SimulateMinimizeFrame = 0;
        uint64_t m_SimulateRestoreFrame = 0;
        uint64_t m_SimulateCloseRequestFrame = 0;
        uint64_t m_AssetSettleRenderedBaseline = 0;
        bool m_bWaitForAssetSettle = false;
        bool m_bObservedPendingAssets = false;
        bool m_bAssetSettleBaselineLatched = false;
        // --capture-png: 描画フレーム数の終了条件に達したら最終出力を取得してPNGに保存し、保存後に終了する。
        Container::String m_CapturePngPath;
        uint64_t m_CaptureRequestedRenderedFrame = 0;
        bool m_bCaptureRequested = false;
        // --capture-hdr: 同じフレームのブルーム前のシーンの色を、PNG の横へ放射輝度の HDR として書く（開発ビルドだけ）。
        bool m_bCaptureHdr = false;
        // --capture-aov: 同じフレームの GBuffer の生の値（アルベド・法線・粗さ・深度）を、PNG の横へ浮動小数の画像として書く（開発ビルドだけ）。
        bool m_bCaptureAov = false;
        // --aov-export= などの AOV の書き出しの設定（--capture-aov と併せた 1 枚の撮影で SaveCapturedAov に渡す。開発ビルドだけ読む）。
        Rendering::AovExportOptions m_CaptureAovExport;
    };

} // namespace NorvesLib::Core::Engine

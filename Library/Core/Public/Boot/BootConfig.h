#pragma once

#include <cstdint>

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Container/PointerTypes.h"
#include "Debug/DebugConfig.h"
#include "Engine/DisplaySettings.h"
#include "Engine/FixedStepSettings.h"
#include "RHI/RHIDeviceDesc.h"
#include "Rendering/ShadowMethod.h"

namespace NorvesLib::Core::Application
{
    class IApplicationHandler;
}

namespace NorvesLib::Core::Boot
{

    /**
     * @brief 起動前の確認結果に応じて行う処理。
     */
    enum class PreflightResult : uint8_t
    {
        Continue,    // そのまま初期化へ進む
        ExitSuccess, // ストア経由で起動し直した場合など、初期化せずに終了コード 0 で終える
        Fail,        // 初期化せずに理由を窓で知らせ、終了コード 1 で終える
    };

    /**
     * @brief 起動前の確認結果と、失敗した場合の理由。
     */
    struct PreflightOutcome
    {
        PreflightResult Result = PreflightResult::Continue;
        Container::String Reason; // Fail のときに表示する理由（UTF-8）
    };

    /**
     * @brief アプリケーション起動設定構造体
     *
     * ゲーム側でこの構造体を設定し、ライブラリに渡すことで
     * アプリケーションの起動動作をカスタマイズします。
     */
    struct BootConfig
    {
        // ========== ウィンドウ設定 ==========

        /**
         * @brief ウィンドウタイトル
         */
        Container::String WindowTitle = TEXT("NorvesLib Application");

        /**
         * @brief 起動時の表示設定。モード、クライアント領域の大きさ（物理 px）、モニター、
         * VSync、フォーカスを失ったときの動作などを指定する。既定は 1280×720 のウィンドウ。
         * Per-Monitor V2 では DPI によらず、表示倍率が 100% を超えても指定した大きさで描画する。
         * DPI の異なるモニターへ移動すると、OS が提案した矩形に合わせて大きさも変わる。
         * 実行中に設定を変更するには Engine::ApplyDisplaySettings を使う。
         */
        Engine::DisplaySettings Display;

        /**
         * @brief true の場合、主窓を作る前に起動時の Display.Mode を Borderless に置き換える。
         * 排他フルスクリーンは使わず、モニター全体を覆う枠なしの窓を作る。
         * LoadDisplaySettings で保存済みの表示設定を読み込んだ場合は、そのモードを優先する。
         * 撮影時や --window-size を指定した場合は、ウィンドウ表示に固定する。
         */
        bool bFullscreen = false;

        using DisplaySettingsLoader = void (*)(Engine::DisplaySettings& display);

        /**
         * @brief 保存された表示設定で display を上書きする関数（任意）。
         * ユーザーデータの場所が決まった後、主窓を作る前に ApplicationProcessor が 1 回だけ呼ぶ。
         * 撮影の起動（--capture- で始まる引数がある場合）では呼ばない。
         * CreateApplicationBootConfig の時点ではユーザーデータの場所が決まっていないため、保存値はここで読む。
         */
        DisplaySettingsLoader LoadDisplaySettings = nullptr;

        /**
         * @brief ウィンドウを前面に出さず、フォーカスを奪わずに表示する（--window-background。自動の検証の起動用）
         */
        bool bWindowBackground = false;

        /**
         * @brief ウィンドウリサイズ可能
         */
        bool bResizable = true;

        // ========== エンジン設定 ==========

        /**
         * @brief 画面空間の Canvas（製品の UI の描き先）を起動時に作るか。
         * 起動引数 --enable-canvas-view と同じ経路で作る。
         * --capture-png の撮影では、--capture-ui が無ければ作らない（撮影は最終出力だけを写す）。
         */
        bool bEnableCanvasView = false;

        /**
         * @brief レンダースレッドを有効にするか
         *
         * true の場合は既定のマルチスレッドレンダリング、false の場合は
         * GameThread 上でインライン描画するシングルスレッド経路を使用します。
         */
        bool bEnableMultiThreadedRendering = true;

        /**
         * @brief ターゲットフレームレート（FPS）
         * 0以下の場合は無制限
         */
        float TargetFrameRate = 60.0f;

        // 物理/キャラクターの固定更新。描画FPSとは独立、比較用に60/120を選ぶ。
        uint32_t FixedUpdateRateHz = Engine::DefaultFixedUpdateRateHz;

        // ゲームが終了を保留した後、この秒数内の再要求で強制終了する。確認を出せない場合の逃げ道で、10 秒は根拠のない仮値。
        float CloseRequestForceExitSeconds = 10.0f;

        /**
         * @brief デバッグコンソール有効（Windowsのみ）
         */
        bool bEnableDebugConsole = true;

        /**
         * @brief 太陽の影の方式の既定（起動引数 --shadow-method で上書きされる）
         *
         * 検証アプリ（golden など）は既定の CSM のまま、Game は VSM にする。
         */
        Rendering::ShadowMethod DefaultSunShadowMethod = Rendering::ShadowMethod::Csm;

        /**
         * @brief 点光源の影の方式の既定（起動引数 --point-shadow-method で上書きされる）
         *
         * 検証アプリ（golden など）は既定のキューブのまま、Game は VSM にする。VSM は太陽が VSM のときだけ効く。
         */
        Rendering::PointShadowMethod DefaultPointShadowMethod = Rendering::PointShadowMethod::Cube;

        // ========== RHI設定 ==========

        /**
         * @brief 使用するグラフィックスAPI
         * Default の場合はプラットフォームの既定APIが選択されます（現在 Windows では Vulkan）。
         */
        RHI::GraphicsAPI Api = RHI::GraphicsAPI::Default;

        /**
         * @brief RHI バリデーションレイヤーを有効にするか
         * デフォルトは Debug ビルドで true、Release ビルドで false（NORVES_BUILD_DEBUG 連動）。
         * 開発ビルド（Debug・RelWithDebInfo）では起動引数 --validation-layer で true にできる（AppLauncher が読む。
         * Release では引数を受け付けない）。
         */
#if NORVES_BUILD_DEBUG
        bool bEnableRHIValidation = true;
#else
        bool bEnableRHIValidation = false;
#endif

        // ========== ロギング設定 ==========

        /**
         * @brief ログファイル名
         */
        Container::String LogFileName = TEXT("Game.log");

        /**
         * @brief ログを標準出力にも出すか（Windowsのみ意味を持つ）
         *
         * NorvesEditor 連携（--bridge-port）では Game の stdout は READY ハンドシェイク
         * 専用の継承パイプであり、ログが混じるとエディタの READY 検出を壊す。エディタ
         * モードではこれを false にして Logger を file 出力のみにする（WindowsEntryPoint
         * が設定）。通常起動では true。
         */
        bool bLogToStdout = true;

        // ========== コマンドライン引数 ==========

        /**
         * @brief コマンドライン引数リスト
         *
         * エンジン側エントリポイント（WindowsEntryPoint 等）が設定します。
         * ゲーム側の CreateApplicationBootConfig では設定不要です。
         */
        Container::VariableArray<Container::String> Arguments;

        using ArgumentsConfigurator = void (*)(BootConfig &config);

        /**
         * @brief 起動引数（Arguments）を読んで起動設定を整える関数（任意）。
         * エントリポイントが Arguments を設定した後、ApplicationProcessor の初期化の前に 1 回だけ呼ばれる。
         * CreateApplicationBootConfig の中では Arguments がまだ空なので、引数で決める設定はここで行う。
         */
        ArgumentsConfigurator ConfigureFromArguments = nullptr;

        using PreflightCheckFunction = PreflightOutcome (*)(const BootConfig& config);

        /**
         * @brief 起動前の確認を行う関数（任意）。
         * 起動引数（Arguments）は設定済みで、ConfigureFromArguments の後、
         * ApplicationProcessor の初期化前に 1 回だけ呼ばれる。nullptr なら確認を行わない。
         */
        PreflightCheckFunction PreflightCheck = nullptr;

        // ========== ハンドラ作成 ==========

        /**
         * @brief ApplicationHandlerを作成する関数ポインタ型
         */
        using HandlerCreator = Container::TSharedPtr<Application::IApplicationHandler> (*)();

        /**
         * @brief ApplicationHandler作成関数
         * ゲーム側で必ず設定すること
         */
        HandlerCreator CreateHandler = nullptr;

        /**
         * @brief セーブ・設定・クラッシュ報告を置く %LOCALAPPDATA%/NorvesLib/<名前>/ のフォルダ名。
         * ASCII の内部 ID を指定する。空なら実行ファイル名から拡張子を除いたものを使う。
         */
        Container::String UserDataFolderName;
    };

    /** @brief 設定したフォルダ名、空なら拡張子を除いた実行ファイル名を返す。取得できなければ NorvesLib を返す。 */
    Container::String ResolveUserDataFolderName(const BootConfig& config);

    /** @brief 起動引数と環境変数から、致命的なエラーを知らせる窓を非表示にするか決める。 */
    bool ShouldSuppressFatalErrorDialog(const BootConfig& config);

    /**
     * @brief デフォルトのBootConfigを作成
     * @return デフォルト設定のBootConfig
     */
    inline BootConfig CreateDefaultBootConfig()
    {
        return BootConfig{};
    }

} // namespace NorvesLib::Core::Boot

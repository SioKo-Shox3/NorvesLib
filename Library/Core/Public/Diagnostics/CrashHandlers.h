// 異常終了のハンドラを設置し、起動や描画の失敗を報告する。
#pragma once

namespace NorvesLib::Core::Diagnostics
{
    /**
     * @brief WinMain で起動引数を解析した直後に 1 回呼ぶ。デバッガの接続中や 2 回目以降は何もせず false を返す。
     * 実行ファイル名を仮の退避先に使い、報告の初期化後にプロセスと呼び出し元のスレッドにハンドラを設置する。
     * 呼び出し元を GameThread として登録し、スレッドの開始と命名のフックを設定したら true を返す。
     */
    bool InstallHandlers() noexcept;

    /** @brief InstallHandlers による設置が済んでいれば true を返す。 */
    bool AreCrashHandlersInstalled() noexcept;

    /**
     * @brief Engine::ReportFatalError が最初に記録した描画の致命的な失敗を報告する。窓は出さない。
     * 起動中は失敗の理由を記録し、描画の種別と文を保留する。
     * 起動中以外は bGpuLost に応じて GpuLost または FatalRender として報告し、書けたら報告済みの印を残す。
     */
    void ReportRenderFatal(bool bGpuLost, const char* message) noexcept;

    /** @brief ApplicationProcessor::Initialize の前に呼び、起動中の失敗の記録を始める。 */
    void BeginStartupPhase() noexcept;

    /**
     * @brief 起動に成功した場合だけ、保留した描画の失敗を元の種別で 1 回報告する。
     * 起動に失敗した場合は理由を残し、呼び出し側が ReportStartupFailure で報告する。
     */
    void EndStartupPhase(bool bSucceeded) noexcept;

    /** @brief nullptr と空文字を除き、最初の起動失敗の理由だけを終端込みで 512 バイト以内に収めて記録する。 */
    void SetStartupFailureReason(const char* reason) noexcept;

    /**
     * @brief 記録した理由があればその内容を、なければ fallbackReason を使って StartupFailure を報告する。
     * 書けたら報告済みの印を残して true を返す。窓は出さない。
     */
    bool ReportStartupFailure(const char* fallbackReason) noexcept;

    /**
     * @brief 報告後の終了処理で、直近の報告フォルダがあればその場所を添えて窓を出し、閉じるまで待つ。
     * 表示を抑止するかは呼び出し側が決める。補助スレッドを使えなければ呼び出し元で表示する。
     */
    void ShowFatalErrorDialogWithReport(const char* titleUtf8, const char* messageUtf8) noexcept;
} // namespace NorvesLib::Core::Diagnostics

// 起動ごとの状態を記録し、報告を残せずに終わった前回の起動を見つける。
#pragma once

#include <cstdint>

namespace NorvesLib::Core::Diagnostics
{
    /** @brief 前回の起動が残した状態 */
    enum class PreviousSessionState : uint8_t
    {
        None,     ///< .session が無い、読めない、または状態が不明
        Clean,    ///< 正常に終了した
        Running,  ///< 実行中の印を残して異常終了した
        Reported  ///< 報告を書いて終了した
    };

    /** @brief .session で使う状態名を返す。状態が不明なら none を返す */
    const char* ToString(PreviousSessionState state) noexcept;

    /** @brief 前回の起動の情報と、今回の起動時に保存した手がかり */
    struct PreviousSessionInfo
    {
        PreviousSessionState State = PreviousSessionState::None;
        uint32_t ProcessId = 0;
        char BuildId[64] = {};
        /** Reported のときの前回の報告フォルダ（UTF-8）。無ければ空 */
        char ReportDirectory[3 * 1024] = {};
        /** Running のときに退避を終えた <reports>/<yyyyMMdd-HHmmss>-unknown-exit/（UTF-8）。失敗したら空 */
        char UnknownExitDirectory[3 * 1024] = {};
        /** Running のときに記録した前回のログの絶対パス（UTF-8）。無ければ空 */
        char LogPath[sizeof(ReportDirectory)] = {};
        /** 前回のログを写せたか */
        bool bCopiedLog = false;
        /** 値が空でも log の項目があれば true */
        bool bHasLogField = false;
        /** 前回のログが 64 MiB を超えていたためコピーを省いたか */
        bool bLogTooLarge = false;
    };

    /**
     * @brief 平常時に一度だけ呼び、前回の .session を読んでから今回の状態を running として記録する。ヒープを使う。
     * 一時フォルダに切り替わった場合は、そこに .session がないときだけ元の Reports の .session を読む。
     * 前回が running なら時刻付きの unknown-exit フォルダを作り、前回の .session を session.txt に写す。
     * 前回の log に記録されたログを同じ名前で写す。log の項目が無い場合だけ今回のパスを使う。
     * 退避か記録に失敗したら、別の一時フォルダで未完の処理を一度だけやり直す。
     * 前回の running を退避し、別の場所に今回の .session を書けたら、読み取った .session の削除を試みる。
     * 削除に失敗しても今回の記録は成功とする。
     * @param reportsDirectory 今回の保存先。取得できなければ nullptr を渡し、前回の情報だけを調べる。
     * @param currentLogPathUtf8 今回のログの絶対パス（UTF-8）。空文字、改行を含むパス、LogPath に収まらないパスなら空の log= を書く。
     * nullptr なら前回のログも写さず、空の log= を書く。
     * @return 必要な退避を済ませ、今回の .session を書けたら true。2 回目以降は何もせず false
     */
    bool BeginCrashSession(const wchar_t* reportsDirectory, const char* currentLogPathUtf8);

    /** @brief 今回の .session を記録できたかを返す。正常終了後や報告後も true を保つ。 */
    bool IsCrashSessionRecorded() noexcept;

    /** @brief BeginCrashSession が読んだ前回の状態を返す。呼ぶ前は State が None */
    const PreviousSessionInfo& GetPreviousCrashSession() noexcept;

    /**
     * @brief 報告を書けた後、状態を reported として報告フォルダとともに記録する。ヒープや CRT のロックは使わない。
     * BeginCrashSession の前は何もしない。何度呼んでもよい。
     */
    void MarkCrashSessionReported(const wchar_t* reportDirectory) noexcept;

    /** @brief 正常終了時に、今回の報告が無ければ clean を記録する。BeginCrashSession の前は何もしない */
    void EndCrashSession() noexcept;
} // namespace NorvesLib::Core::Diagnostics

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
        /** 1601 年 1 月 1 日 0 時（UTC）から起動までの時間（100 ns 単位）。start が無ければ 0 */
        uint64_t StartTime = 0;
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

    /** @brief 起動時の記録と前回のログの退避結果 */
    struct CrashSessionStartResult
    {
        bool bRecorded = false;        ///< 今回の .session を書けたか
        bool bPreviousLogSaved = true; ///< 前回のログを写せたか。写す必要がなければ true
        bool bUseAlternateLog = false; ///< 呼び出し側が今回のログを別名で開くべきか
    };

    /**
     * @brief 平常時に一度だけ呼び、前回の状態を調べて今回の .session に running を書く。ヒープを使う。
     * 指定先と一時フォルダの .session のうち、start が大きい方を前回とする。旧形式の start は 0 とみなす。
     * 同じ値なら running を優先し、両方が running なら指定先を使う。
     * 前回が running なら、今回の保存先の unknown-exit フォルダに session.txt と前回のログを写す。
     * log の項目が無ければ今回のパスを使い、値が空ならログは写さない。
     * 退避先への書き込みや今回の記録に失敗したら、一時フォルダで未完の処理を一度だけやり直す。
     * 前回と今回のログが同じ既存ファイルで、ログの退避か今回の記録ができなければ、今回のログに別名を使う。
     * @param reportsDirectory 今回の保存先。nullptr なら前回の情報と別名の要否だけを調べる。
     * @param currentLogPathUtf8 今回のログの絶対パス（UTF-8）。nullptr ならログを写さず、別名も使わず、空の log= を書く。
     * @param alternateLogPathUtf8 別名で開くときに running の log= に書く絶対パス（UTF-8）。
     * nullptr、空文字、改行を含むパス、LogPath に収まらないパスなら、別名で開く場合も log= を空にする。
     * @return 今回の記録と前回のログの退避の成否、別名を使うかどうか。2 回目以降は何もせず既定値を返す。
     */
    CrashSessionStartResult BeginCrashSession(const wchar_t* reportsDirectory, const char* currentLogPathUtf8,
                                              const char* alternateLogPathUtf8);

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

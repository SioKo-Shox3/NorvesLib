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
        /** Running のときに作った <reports>/<yyyyMMdd-HHmmss>-unknown-exit/（UTF-8）。作れなければ空 */
        char UnknownExitDirectory[3 * 1024] = {};
        /** Running のときに記録した前回のログの絶対パス（UTF-8）。無ければ空 */
        char LogPath[sizeof(ReportDirectory)] = {};
        /** 前回のログを写せたか */
        bool bCopiedLog = false;
    };

    /**
     * @brief 平常時に一度だけ呼び、前回の .session を読んでから今回の状態を running として記録する。ヒープを使う。
     * 前回が running なら時刻付きの unknown-exit フォルダを作り、前回の .session を session.txt に写す。
     * 前回の log に記録されたログを同じ名前で写す。log の項目が無い場合だけ今回のパスを使う。
     * @param currentLogPathUtf8 今回のログの絶対パス（UTF-8）。nullptr ならログの退避もパスの記録もしない。
     * @return 今回の .session を書けたら true。2 回目以降は何もせず false
     */
    bool BeginCrashSession(const wchar_t* reportsDirectory, const char* currentLogPathUtf8);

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

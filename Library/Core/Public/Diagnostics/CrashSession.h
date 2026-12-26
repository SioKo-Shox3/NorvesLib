// 起動ごとの状態を記録し、報告を残せずに終わった前回の起動を見つける。
#pragma once

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Diagnostics
{
    /** .session 全体の読み書きに使うバイト数の上限 */
    inline constexpr size_t MaxSessionBytes = 16 * 1024;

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
        /**
         * Running のときに最後に退避できた <reports>/<yyyyMMdd-HHmmss>-unknown-exit/（UTF-8）。
         * 一時フォルダにも退避できればそちらのパス。どこにも退避できなければ空。
         */
        char UnknownExitDirectory[3 * 1024] = {};
        /** Running のときに記録した前回のログの絶対パス（UTF-8）。.session から読み取ったパス全体を保持する。無ければ空 */
        char LogPath[MaxSessionBytes] = {};
        /** 前回のログを少なくとも 1 か所に写せたか */
        bool bCopiedLog = false;
        /** 値が空でも log の項目があれば true */
        bool bHasLogField = false;
        /** 前回のログが 64 MiB を超えていたためコピーを省いたか */
        bool bLogTooLarge = false;
    };

    /** @brief 起動時の記録と前回のログの退避結果 */
    struct CrashSessionStartResult
    {
        bool bRecorded = false; ///< 今回の .session を書けたか
        /** 前回のログを写せたか。写す必要がなければ true。ログの確認や読み取りで例外が出たときは false */
        bool bPreviousLogSaved = true;
        /** 前回を判定できないか、同じファイルにある前回のログを保護する必要があるとき、今回だけ別名で開く。 */
        bool bUseAlternateLog = false;
    };

    /**
     * @brief 平常時に一度だけ呼び、前回の状態を調べて今回の .session に running を書く。ヒープを使う。
     * 指定先と一時フォルダで、state が running、clean、reported のいずれかの .session を探す。
     * 有効な印が 1 つならそれを使い、2 つなら start が大きい方を選ぶ。旧形式の start は 0 とみなす。
     * 同じ値なら running を優先し、両方が running なら指定先を使う。
     * 前回が running なら、保存先の unknown-exit フォルダに session.txt と読めた前回のログを写してから今回の印を書く。
     * log の項目が無ければ今回のパスを使い、値が空ならログは写さない。
     * 指定先での退避や今回の記録に失敗したときは、例外が出た場合も含めて一時フォルダでやり直す。
     * 保存先を切り替えた場合も、読み込んだ内容をそこへ退避してから印を書く。
     * 元の保存先に退避したファイルは残す。
     *
     * 次の場合は前回を判定できないため、開発ビルドでは今回の起動だけログを別名で開く。次回は改めて印を選ぶ。
     * - どちらかの .session が読めない（16 KiB 超を含む）。パスの作成中や読み取り中に例外が出た場合も、
     *   その .session だけを読めなかったものとし、もう一方に有効な印があれば退避に使う。
     * - 2 つの .session が同じファイルかどうかの確認で例外が出た。両方を読み、上の規則で前回の印を選ぶ。
     * - 有効な印が 1 つもなく、読み取った .session が空か state が不明。
     * - 前回と今回のログが同じファイルかどうかの確認中や、前回のログの読み取り中に例外が出た。
     *   ログは写さず、session.txt の退避と今回の .session の書き込みを続ける。
     *
     * 前回を判定できても、前回と今回のログが同じ既存ファイルで、ログの退避か今回の記録に失敗したときは別名を使う。
     * 通常の名前でも別名でも、絶対パスを取得できない場合（nullptr または空文字）、パスに改行がある場合、
     * パスを書くと末尾の改行を含めて .session 全体が 16 KiB を超える場合だけ、running の log= を空にする。
     * @param reportsDirectory 今回の保存先。nullptr なら前回の情報と別名の要否だけを調べる。
     * @param currentLogPathUtf8 通常の名前で開くログの絶対パス（UTF-8）。nullptr ならログを写さず、別名も使わず、空の log= を書く。
     * @param alternateLogPathUtf8 別名で開くログの絶対パス（UTF-8）。log= が空でも別名を使うかどうかは変わらない。
     * @return 今回の記録と前回のログの退避の成否、別名を使うかどうか。2 回目以降は何もせず既定値を返す。
     */
    [[nodiscard]] CrashSessionStartResult BeginCrashSession(const wchar_t* reportsDirectory,
                                                            const char* currentLogPathUtf8,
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

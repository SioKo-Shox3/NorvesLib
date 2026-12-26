#pragma once

#include <cstdint>

namespace NorvesLib::Core::Platform
{

    /**
     * @brief クラッシュ報告に使うプラットフォーム関数群
     *
     * 宣言は共通。実装はプラットフォーム別翻訳単位（Windows は
     * Private/Platform/Windows/WindowsPlatformCrash.cpp）で行う。
     * どの関数もヒープや CRT のロックを使わない。
     * 文字数・バイト数を返す関数は、NUL を除いた実際に書いた数を返す。
     * outChars または outBytes が 1 以上なら、出力を必ず NUL で終える。
     */

    /** @brief クラッシュ報告用のファイルハンドル。無効値は nullptr */
    using CrashFileHandle = void*;

    struct CrashLocalTime
    {
        uint16_t Year;
        uint16_t Month;
        uint16_t Day;
        uint16_t Hour;
        uint16_t Minute;
        uint16_t Second;
    };

    struct CrashSystemInfo
    {
        uint32_t OsMajor;
        uint32_t OsMinor;
        uint32_t OsBuild;
        uint64_t TotalPhysicalBytes;
        uint64_t AvailablePhysicalBytes;
        uint32_t ProcessorCount;
        uint32_t ProcessId;
        double UptimeSeconds;
    };

    inline constexpr uint32_t CrashModuleNameChars = 64;

    struct CrashExceptionDetail
    {
        bool bValid;
        uint32_t Code;
        uint64_t Address;
        uint64_t ModuleBase;
        /** @brief パスを除いたモジュールのファイル名 */
        wchar_t ModuleName[CrashModuleNameChars];
    };

    enum class CrashDumpResult : uint8_t
    {
        Written,
        Failed,
        TimedOut
    };

    /** @brief 途中のフォルダも作る。目的のフォルダが既にあれば true を返す */
    bool CreateCrashDirectoryTree(const wchar_t* path) noexcept;

    /** @brief 1 段だけ作る。作成できたら true、既にあれば bAlreadyExists に true を入れて false */
    bool CreateCrashDirectory(const wchar_t* path, bool& bAlreadyExists) noexcept;

    /** @brief 空のフォルダを削除できたら true を返す */
    bool RemoveCrashDirectory(const wchar_t* path) noexcept;

    /** @brief ファイルがないか、内容を変えずに書き込みと削除の権限で開けたら true を返す */
    bool CanReplaceCrashFile(const wchar_t* path) noexcept;

    /** @brief 起動時にログや保存先の絶対パスが同じファイルまたはフォルダを指すか調べる */
    bool AreCrashPathsEquivalent(const wchar_t* first, const wchar_t* second) noexcept;

    /** @brief 書き込み用にファイルを新規作成または上書きする。Windows では CREATE_ALWAYS を使う */
    CrashFileHandle OpenCrashFileForWrite(const wchar_t* path) noexcept;

    bool WriteCrashFile(CrashFileHandle file, const void* data, uint32_t bytes) noexcept;
    void CloseCrashFile(CrashFileHandle file) noexcept;
    void GetCrashLocalTime(CrashLocalTime& out) noexcept;
    /** @brief 1601 年 1 月 1 日 0 時（UTC）からの経過時間を 100 ns 単位で返す */
    uint64_t GetCrashUtcFileTime() noexcept;
    uint32_t GetCrashCurrentThreadId() noexcept;

    /**
     * @brief 起動時に記憶した一時フォルダのパスを末尾の区切り付きで書き、文字数を返す。失敗時は 0 を返す。
     * InitializeCrashDumpWriter の初回呼び出し時に %TEMP%、%TMP% の順で絶対パスを求める。
     * どちらからも取得できなければ GetTempPathW を使う。報告時には環境変数を読み直さない。
     */
    uint32_t GetCrashTempDirectory(wchar_t* out, uint32_t outChars) noexcept;

    /** @brief ローダーロックを取らずにシステム情報を得る。OS の版は起動時の写しを使う */
    void GetCrashSystemInfo(CrashSystemInfo& out) noexcept;
    uint32_t GetCrashCommandLine(wchar_t* out, uint32_t outChars) noexcept;

    /** @brief 平常時の初期化だけで使う。環境ブロックのロックを取るため、報告中は呼ばない */
    uint32_t GetCrashEnvironmentVariable(const wchar_t* name, wchar_t* out, uint32_t outChars) noexcept;

    /**
     * @brief 2 つのコード点を大文字・小文字を区別せずに比べる。
     * 両側の 6 種類の特殊なコード点を先に畳む。
     * 両方が ASCII なら ASCII の大文字の表で比べる。
     * 両方が BMP で片方でも ASCII の範囲外なら OS の大文字の表で比べる。
     * 補助平面は Unicode の単純な大文字・小文字の対応を示す 8 範囲の表で比べる。
     * ヒープもロックも使わない。
     */
    bool CodePointsEqualIgnoreCaseForCrash(uint32_t a, uint32_t b) noexcept;

    /**
     * @brief 例外情報を写し、ローダーロックを取らずに例外アドレスのモジュールを調べる
     * platformExceptionPointers が nullptr なら bValid を false にする。
     */
    void DescribeCrashException(const void* platformExceptionPointers, CrashExceptionDetail& out) noexcept;

    uint32_t WideToUtf8ForCrash(const wchar_t* src, uint32_t srcChars, char* out, uint32_t outBytes) noexcept;

    /** @brief UTF-8 として妥当ならそのまま写し、妥当でなければ ACP の文字列として UTF-8 に変換する */
    uint32_t NarrowToUtf8ForCrash(const char* src, uint32_t srcBytes, char* out, uint32_t outBytes) noexcept;

    /**
     * @brief 固有のスタックを持つ専用スレッドとイベントを作る。複数回呼べる
     * 初回の呼び出しで OS の版、%TEMP%、モジュール名の照会に使う関数のポインタを写す。
     */
    bool InitializeCrashDumpWriter() noexcept;

    void ShutdownCrashDumpWriter() noexcept;

    /**
     * @brief 専用スレッドにダンプを書かせ、最大 timeoutMilliseconds ミリ秒待つ
     *
     * 専用スレッドが要求を受けられない場合は書かずに Failed を返す。
     * 例外情報は静的領域に写してから専用スレッドに渡す。comment は CommentStreamA に入れる。
     */
    CrashDumpResult WriteCrashMiniDump(const wchar_t* path, const void* platformExceptionPointers,
                                      uint32_t crashedThreadId, const char* comment,
                                      uint32_t timeoutMilliseconds) noexcept;

    /**
     * @brief クラッシュ時にハンドラから呼ぶ受け口。どの関数も例外を投げない。
     * UEF と CRT のハンドラに最初に入ったスレッドだけが受け口を呼び、補助スレッドを除く他のスレッドはプロセスの終了を待つ。
     * 同じスレッドでの再入時や報告中の補助スレッドの異常時は、受け口を呼ばず各ハンドラの終了処理に直ちに進む。
     */
    struct CrashHandlerCallbacks
    {
        /** 未処理の SEH 例外。戻ると未処理例外フィルタ（UEF）は EXCEPTION_EXECUTE_HANDLER を返し、プロセスは例外コードで終了する。 */
        void (*OnUnhandledException)(const void* platformExceptionPointers, uint32_t threadId) noexcept;
        /** std::terminate から呼ぶ。戻ると TerminateCrashedProcess(CrashAbortExitCode) で終了する。 */
        void (*OnTerminate)() noexcept;
        /** abort() の SIGABRT で呼ぶ。戻ると TerminateCrashedProcess(CrashAbortExitCode) で終了する。 */
        void (*OnAbortSignal)() noexcept;
        /** 純粋仮想関数の呼び出しで使う。戻ると TerminateCrashedProcess(CrashAbortExitCode) で終了する。 */
        void (*OnPureCall)() noexcept;
        /** CRT が不正な引数を検出したときに呼ぶ。戻ると TerminateCrashedProcess(CrashAbortExitCode) で終了する。 */
        void (*OnInvalidParameter)() noexcept;
    };

    /** @brief abort() と同じ終了コード */
    inline constexpr uint32_t CrashAbortExitCode = 3;

    enum class CrashFilterState : uint8_t
    {
        NotInstalled, ///< プロセスのハンドラの設置が済んでいないため、何もしなかった
        Kept,         ///< 直前の UEF は自分のものだった
        Restored      ///< 別の UEF に置き換えられていたため、自分のものに戻した
    };

    /** @brief IsDebuggerPresent でデバッガの接続を調べる */
    bool IsCrashDebuggerAttached() noexcept;

    /**
     * @brief プロセス全体の未処理例外、純粋仮想関数の呼び出し、CRT の不正な引数を扱うハンドラを設置する。
     * 受け口の表を静的領域に写し、abort() のメッセージ表示と障害報告を無効にする。
     * 2 回目以降は何もせず false を返す。
     */
    bool InstallCrashProcessHandlers(const CrashHandlerCallbacks& callbacks) noexcept;

    /**
     * @brief 呼び出し元のスレッドで例外処理用に 64 KiB のスタックを確保し、terminate と SIGABRT を設定する。
     * MSVC の terminate ハンドラはスレッドごとに設定するため、各スレッドの開始時に呼ぶ。
     * InstallCrashProcessHandlers による設置が済んでいなければ何もしない。
     */
    void InstallCrashThreadHandlers() noexcept;

    /** @brief ドライバなどが差し替えることのある UEF を設定し直し、直前も自分のものだったかを返す */
    CrashFilterState ReinstallCrashUnhandledExceptionFilter() noexcept;

    /**
     * @brief クラッシュしたスレッドとは別のスレッドで窓を出すため、function(context) を新しいスレッドで実行し、終了を待つ。
     * 補助スレッドが使用中の場合や作成・起動に失敗した場合は function を呼ばずに false を返す。
     * 報告中に補助スレッドがクラッシュした場合や終了待ちに失敗した場合は、報告をやり直さずプロセスを終了する。
     */
    bool RunOnCrashHelperThread(void (*function)(void* context), void* context) noexcept;

    /** @brief TerminateProcess で現在のプロセスを終了する */
    [[noreturn]] void TerminateCrashedProcess(uint32_t exitCode) noexcept;

} // namespace NorvesLib::Core::Platform

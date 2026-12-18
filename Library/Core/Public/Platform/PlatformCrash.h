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

    /** @brief 書き込み用にファイルを新規作成または上書きする。Windows では CREATE_ALWAYS を使う */
    CrashFileHandle OpenCrashFileForWrite(const wchar_t* path) noexcept;

    bool WriteCrashFile(CrashFileHandle file, const void* data, uint32_t bytes) noexcept;
    void CloseCrashFile(CrashFileHandle file) noexcept;
    void GetCrashLocalTime(CrashLocalTime& out) noexcept;
    uint32_t GetCrashCurrentThreadId() noexcept;

    /**
     * @brief 起動時に写した %TEMP% を末尾の区切り付きで書き、文字数を返す。失敗時は 0
     * 写しがなければ 0 を返す。報告時の環境参照を避けるため、InitializeCrashDumpWriter を先に呼ぶ。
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

} // namespace NorvesLib::Core::Platform

#pragma once

#include <cstdint>

namespace NorvesLib::Core::Diagnostics
{
    /** @brief クラッシュ報告を作るきっかけ */
    enum class CrashKind : uint8_t
    {
        Crash,
        Terminate,
        Abort,
        FatalRender,
        GpuLost,
        StartupFailure,
        Hang,
        DebugTest
    };

    /** @brief report.txt の kind= に書く、列挙子と同じ名前を返す */
    const char* CrashKindToString(CrashKind kind) noexcept;

    struct CrashExceptionInfo
    {
        /** @brief プラットフォーム固有の例外情報。Windows では EXCEPTION_POINTERS* */
        const void* PlatformExceptionPointers = nullptr;
        /** @brief 例外が起きたスレッドの ID。0 なら呼び出し元のスレッド */
        uint32_t ThreadId = 0;
        /** @brief C++ 例外の what() が返す文字列 */
        const char* What = nullptr;
    };

    inline constexpr uint32_t CrashGpuNameBytes = 256;

    struct CrashGpuInfo
    {
        char DeviceName[CrashGpuNameBytes];
        uint32_t VendorId;
        uint32_t DeviceId;
        uint32_t DriverVersion;
        uint32_t ApiVersion;
    };

    inline constexpr uint32_t CrashPathChars = 1024;
    inline constexpr uint32_t CrashDumpTimeoutMilliseconds = 30000;
    inline constexpr uint32_t CrashReportPassHistoryCount = 64;

    /**
     * @brief 報告作成の手順 ④ で reportDirectory に gpu_fault.txt と gpu_fault.bin を書く関数
     *
     * ファイルの中身は G19-GR112-GPU-LOST で定める。
     */
    using CrashGpuFaultWriter = void (*)(const wchar_t* reportDirectory);

    /** @brief 起動時にダンプ専用のスレッドとイベントを作る。複数回呼べる */
    bool InitializeCrashReporter() noexcept;

    void ShutdownCrashReporter() noexcept;

    /**
     * @brief 報告の保存先のルートを設定し、InitializeCrashReporter も呼ぶ
     *
     * 報告は `<root>/Reports/<yyyyMMdd-HHmmss>-<ビルドID>/` に書く。
     * nullptr または空文字なら未設定に戻し、%TEMP%/NorvesLib/ を使う。
     */
    bool ConfigureStorage(const wchar_t* rootDirectory) noexcept;

    /** @brief VulkanDevice の作成時に GPU 情報を静的な領域へ写す */
    void PublishCrashGpuInfo(const CrashGpuInfo& info) noexcept;

    void SetCrashGpuFaultWriter(CrashGpuFaultWriter writer) noexcept;

    /**
     * @brief ①フォルダ、②report.txt、③log_tail.txt、④GPU の書き手、⑤crash.dmp の順で報告を作る
     *
     * ①〜④ではヒープも CRT のロックも使わない。窓は出さない。
     * 同時または入れ子の呼び出しは false で戻る。
     *
     * @return フォルダを作成し、report.txt を書けた場合は true
     */
    bool ReportFatal(CrashKind kind, const char* reason, const CrashExceptionInfo* exceptionInfo) noexcept;

    /** @brief 直近の ReportFatal が作ったフォルダを返す。フォルダがなければ空文字を返す */
    const wchar_t* GetLastCrashReportDirectory() noexcept;

} // namespace NorvesLib::Core::Diagnostics

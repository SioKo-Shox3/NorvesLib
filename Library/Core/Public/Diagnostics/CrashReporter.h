#pragma once

#include <cstdint>

namespace NorvesLib::Core::Boot
{
    struct BootConfig;
}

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

    inline constexpr uint32_t CrashGpuCandidateCapacity = 8;
    inline constexpr uint32_t CrashGpuCandidateReasonBytes = 256;

    /** @brief 列挙した物理デバイス 1 台の選定結果 */
    struct CrashGpuCandidate
    {
        char DeviceName[CrashGpuNameBytes];
        uint32_t ApiVersion;
        /** 選ばれた候補なら true */
        bool bSelected;
        /** 不足する拡張や機能などを示す選定理由をカンマで区切る。条件を満たしていれば空 */
        char MissingReasons[CrashGpuCandidateReasonBytes];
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

    /**
     * @brief 起動時にダンプ専用のスレッドとイベントを作り、伏せ字の情報と %TEMP% と OS の版を写す
     *
     * 伏せ字の情報は USERPROFILE、USERNAME、COMPUTERNAME から取得する。
     * 平常時に複数回呼べる。報告の前に少なくとも一度呼ぶ。
     * 呼ばずに報告すると伏せ字の欄は `<redacted>` になり、%TEMP% への退避と crash.dmp は使えない。
     *
     * @return ダンプ専用のスレッドが使える場合は true
     */
    bool InitializeCrashReporter() noexcept;

    void ShutdownCrashReporter() noexcept;

    /**
     * @brief 報告の保存先のルートを設定し、指定の有無にかかわらず InitializeCrashReporter を呼ぶ
     *
     * 報告は `<root>/Reports/<yyyyMMdd-HHmmss>-<ビルドID>/` に書く。
     * 設定した保存先でも一時フォルダでも、フォルダ名にはビルド ID の先頭から最大 96 文字を使う。
     * パスの上限 1,024 文字から、連番、最長のファイル名、終端を含めてビルド ID 以外の文字数を引く。
     * ビルド ID が残りの文字数を超える場合は末尾を切り、残りがなければビルド ID を省く。
     * report.txt の build_id にはビルド ID 全体を記録する。
     * 起動時に Reports で一時ファイルと子フォルダの作成を試し、既存の .session を置き換えられるかも確かめる。
     * どれかに失敗した場合や nullptr または空文字を渡した場合は未設定に戻し、
     * SetCrashFallbackFolderName の規則で一時フォルダに退避する。
     *
     * @return 退避先を使う場合も InitializeCrashReporter の戻り値を返す。
     * 保存先が長すぎる場合は、保存先を変えずに false を返す。
     */
    bool ConfigureStorage(const wchar_t* rootDirectory) noexcept;

    /** @brief ダンプ用スレッドを再初期化せず、以後の保存先を一時フォルダに切り替える。 */
    void UseCrashFallbackStorage() noexcept;

    /** @brief 前回の .session を調べるため、今回の保存先にかかわらず設定時に指定した Reports のパスを返す。未指定なら空。 */
    void GetRequestedCrashReportsDirectory(wchar_t (&out)[CrashPathChars]) noexcept;

    /**
     * @brief 一時フォルダの下で前回の .session を探す Reports のパスを返す。
     * 保存時と同じく SetCrashFallbackFolderName の規則でパスを決める。
     * フォルダの作成や保存先の切り替えは行わず、取得できなければ空にする。
     */
    void GetCrashFallbackReportsDirectory(wchar_t (&out)[CrashPathChars]) noexcept;

    /**
     * @brief 一時フォルダの下の NorvesLib/<名前>/Reports に使うアプリ名を設定する。
     * アプリ名と一時フォルダのパスが同じなら、ビルドが変わっても同じ名前を選ぶ。
     * ユーザーデータのフォルダ名に使える 255 文字以下の名前なら、一時フォルダを拡張パスで表し、
     * ビルド ID を 0 文字として、時刻の後の '-'、連番 -9、最長のファイル名、終端まで数える。
     * パス全体が 1,024 文字（CrashPathChars）に収まれば元の名前を使う。
     * これらの条件を満たさない場合や拡張パスにできない場合は名前を置き換える。
     * 元の名前が Windows の予約名なら、同じフォルダを指す \\?\ で始まる拡張パスを使う。
     * 今回のビルド ID（先頭 96 文字まで）で最長の報告フォルダのパスが 247 文字、
     * またはファイルのパスが 259 文字を超える場合も同様。どちらも終端は数えない。
     * 名前を置き換える場合は一時フォルダのパスの書き方を変えない。
     * 置き換えには先頭の 64 文字までを使い、ASCII の英数字と '-'、'_'、'.' 以外を '_' に置き換える。
     * '.' と '..' はそれぞれ '_' と '__' に置き換える。nullptr または空文字なら NorvesLib/Reports を使う。
     */
    void SetCrashFallbackFolderName(const wchar_t* name) noexcept;

    /**
     * @brief 起動設定から報告の保存先と窓の抑止を決める。ヒープを使うため、平常時に呼ぶ。
     * Boot::ResolveUserDataFolderName の結果から SetCrashFallbackFolderName と同じ規則で退避先の名前を決める。
     * 途中に NUL があれば元の名前は使わず、NUL の手前までを置き換えの対象にする。
     * RuntimePaths::CollectProcessInputs と RuntimePaths::Resolve で得たユーザーデータの場所を Platform::Utf8ToWide で変換する。
     * Boot::ShouldSuppressFatalErrorDialog の判定を保存する。
     * @return 変換したパス（空なら nullptr）を渡した ConfigureStorage(const wchar_t*) の戻り値。
     */
    bool ConfigureStorage(const Boot::BootConfig& config);

    /** @brief 起動設定を作る前に窓の抑止を設定する。ConfigureStorage(config) が後から上書きする。 */
    void SetCrashDialogSuppressed(bool bSuppressed) noexcept;

    /** @brief 現在の窓の抑止設定を返す。初期値は false。 */
    bool IsCrashDialogSuppressed() noexcept;

    /**
     * @brief <root>/Reports を作り、末尾の区切りを除いたパスを呼び出し側の out に書く。
     * 保存先が未設定か作れない場合は GetCrashFallbackReportsDirectory と同じ退避先を使う。
     * 報告中の静的な作業領域は使わない。outChars は終端を含むバッファの文字数。
     * @return 終端を除いた文字数。失敗した場合は 0。
     */
    uint32_t GetCrashReportsDirectory(wchar_t* out, uint32_t outChars) noexcept;

    /** @brief VulkanDevice の作成時に GPU 情報を静的な領域へ写す */
    void PublishCrashGpuInfo(const CrashGpuInfo& info) noexcept;

    /**
     * @brief 平常時に物理デバイスの選定結果を静的な領域へ写す。
     * count は全候補の件数。先頭から最大 CrashGpuCandidateCapacity 件を読み取り、元の件数も記録する。
     */
    void PublishCrashGpuCandidates(const CrashGpuCandidate* candidates, uint32_t count) noexcept;

    void SetCrashGpuFaultWriter(CrashGpuFaultWriter writer) noexcept;

    /**
     * @brief ①フォルダ、②report.txt、③log_tail.txt、④GPU の書き手、⑤crash.dmp の順で報告を作る
     *
     * 設定先で①か②に失敗した場合は、一時フォルダで①から一度だけやり直す。
     * ①〜④ではヒープも CRT のロックも使わない。窓は出さない。
     * 同時または入れ子の呼び出しは false で戻る。
     *
     * @return フォルダを作成し、report.txt を書けた場合は true
     */
    bool ReportFatal(CrashKind kind, const char* reason, const CrashExceptionInfo* exceptionInfo) noexcept;

    /** @brief 最後に report.txt を書けたフォルダを返す。一度も書けていなければ空文字を返す */
    const wchar_t* GetLastCrashReportDirectory() noexcept;

} // namespace NorvesLib::Core::Diagnostics

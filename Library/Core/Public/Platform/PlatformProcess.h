#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include <cstdint>

namespace NorvesLib::Core::Platform
{

    /**
     * @brief プロセス関連のプラットフォーム関数群
     *
     * 宣言は共通。実装はプラットフォーム別翻訳単位（Windows は
     * Private/Platform/Windows/WindowsPlatformProcess.cpp）で行う。
     */

    /**
     * @brief 実行ファイルのフルパスを取得する
     *
     * Windows では GetModuleFileNameW を使用する。終端を除いて 32767 UTF-16 コード単位までのパスを UTF-8 に変換する。
     * 取得に失敗した場合は空文字列を返す。
     *
     * @return UTF-8 の実行ファイルのフルパス。失敗時は空文字列。
     */
    Container::String GetExecutablePath();

    /**
     * @brief カレント作業ディレクトリを設定する
     *
     * Windows では UTF-8 のパスを UTF-16 に変換し、SetCurrentDirectoryW を使用する。
     * MAX_PATH を超えるパスは 8.3 の短い名前で設定を試みる。
     * 短い名前のないボリュームでは、マニフェストに longPathAware の指定がなければ失敗する。
     *
     * @param path 設定するディレクトリの UTF-8 パス
     * @return 成功した場合 true
     */
    bool SetWorkingDirectory(const Container::String& path);

    /**
     * @brief UTF-8 のパスでカレント作業ディレクトリを設定する。
     * MAX_PATH を超えるパスは 8.3 の短い名前で設定を試みる。
     * 短い名前のないボリュームでは、マニフェストに longPathAware の指定がなければ失敗する。
     * @param path 設定するディレクトリの UTF-8 パス
     * @param outError 失敗時は Win32 のエラーコード、成功時は 0
     * @return 成功した場合 true
     */
    bool SetWorkingDirectory(const Container::String& path, uint32_t& outError);

    /**
     * @brief 実行ファイルが存在するディレクトリを取得する
     *
     * Windows では GetModuleFileNameW で取得したパスを GetExecutablePath() 経由で受け取り、
     * 最後のパス区切り文字より前の部分を切り出す。
     * 失敗した場合は空文字列を返す。
     *
     * @return 実行ファイルが存在するディレクトリの UTF-8 パス。失敗時は空文字列。
     */
    Container::String GetExecutableDirectory();

    /** @brief 子プロセスの照会結果を、実行中、終了、照会失敗に分ける。 */
    enum class ProcessPollStatus : uint8_t
    {
        Running,
        Exited,
        Failed
    };

    /** @brief 子プロセスの状態と、終了時の終了コードまたは照会失敗時のエラーを表す。 */
    struct ProcessPollResult
    {
        ProcessPollStatus Status; ///< 照会した時点の状態。
        uint32_t ExitCode;        ///< Exited のときの終了コード。それ以外は 0。
        uint32_t Error;           ///< Failed のときの Win32 エラーコード。それ以外は 0。
    };

    /**
     * @brief 子プロセスのハンドルを所有する。所有権は移動でのみ渡せる。
     * どのスレッドからでも操作できるが、同じハンドルを複数のスレッドから同時に操作しないこと。
     * 破棄や Reset で子プロセスは停止しない。停止するには TerminateProcess を呼ぶ。
     */
    class ProcessHandle
    {
    public:
        /** @brief 無効なハンドルを作る。 */
        ProcessHandle() noexcept = default;
        /** @brief 子プロセスを止めずにハンドルを閉じる。 */
        ~ProcessHandle();

        /** @brief ハンドルの複製を禁止する。 */
        ProcessHandle(const ProcessHandle&) = delete;
        /** @brief コピーによる代入を禁止する。 */
        ProcessHandle& operator=(const ProcessHandle&) = delete;
        /** @brief ハンドルと記録済みの終了コードを引き継ぎ、移動元を無効にする。 */
        ProcessHandle(ProcessHandle&& other) noexcept;
        /** @brief 現在のハンドルを閉じ、移動元の所有権と照会結果を引き継ぐ。 */
        ProcessHandle& operator=(ProcessHandle&& other) noexcept;

        /** @brief ハンドルを所有していれば、子プロセスの終了後も true を返す。 */
        bool IsValid() const noexcept { return m_Handle != nullptr; }
        /** @brief 起動時のプロセス ID を返す。無効な場合は 0 を返す。 */
        uint32_t GetProcessId() const noexcept { return m_ProcessId; }
        /** @brief 子プロセスを止めずにハンドルを閉じ、ID と照会結果を消す。 */
        void Reset() noexcept;

    private:
        friend ProcessHandle SpawnProcess(const Container::String&, Container::Span<const Container::String>,
            const Container::String&, const Container::String&, uint32_t*);
        friend ProcessPollResult PollProcess(ProcessHandle&);
        friend bool TerminateProcess(ProcessHandle&, uint32_t);

        void* m_Handle = nullptr;
        uint32_t m_ProcessId = 0;
        uint32_t m_ExitCode = 0;
        bool m_bExited = false;
    };

    /** @brief 実行ファイルを argv[0] に置き、Windows の引数の引用規則に従って UTF-8 のコマンドラインを組み立てる。 */
    Container::String BuildProcessCommandLine(const Container::String& executablePath,
        Container::Span<const Container::String> arguments);

    /**
     * @brief 子プロセスをウィンドウなしで起動し、終了を待たずにハンドルを返す。パスと引数は UTF-8。
     * workingDirectory が空なら親の作業ディレクトリを引き継ぐ。
     * 標準入力は NUL とし、標準出力と標準エラーは outputFilePath を上書きして同じファイルに記録する。
     * 失敗時は無効なハンドルを返す。pOutError を指定すると、失敗時は Win32 エラーコード、成功時は 0 を書き込む。
     */
    ProcessHandle SpawnProcess(const Container::String& executablePath, Container::Span<const Container::String> arguments,
        const Container::String& workingDirectory, const Container::String& outputFilePath, uint32_t* pOutError = nullptr);

    /**
     * @brief 終了を待たずに状態を調べる。終了を確認した後は記録した終了コードを返す。
     * ハンドルが無効な場合や照会に失敗した場合は Failed を返す。
     */
    ProcessPollResult PollProcess(ProcessHandle& process);

    /**
     * @brief 指定の終了コードで停止を要求する。要求に成功した場合と既に終了している場合は true を返す。
     * 無効なハンドルや処理の失敗時は false を返す。停止の完了は PollProcess で確認する。
     */
    bool TerminateProcess(ProcessHandle& process, uint32_t exitCode = 1);

    /**
     * @brief std::chrono::steady_clock の時間軸でナノ秒単位の指定時刻まで待つ。
     * 高精度の待機可能タイマーで目標時刻の spinTailNanoseconds 前まで眠り、残りはスピンで待つ。
     * 目標時刻を過ぎていればすぐ戻る。1 回で待つのは最長 1 秒。
     */
    void PreciseSleepUntil(int64_t targetNanoseconds, int64_t spinTailNanoseconds = 500'000);

    /**
     * @brief 呼び出したスレッドにメッセージや入力が届くか、指定時間が過ぎるまで待つ。
     * メッセージは取り出さない。メッセージや入力があれば true を返す。
     */
    bool WaitForPlatformMessages(uint32_t timeoutMilliseconds);

} // namespace NorvesLib::Core::Platform

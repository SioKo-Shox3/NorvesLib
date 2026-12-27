#pragma once

#include <cstdint>

namespace NorvesLib::Core::Diagnostics
{
    /** @brief クラッシュ報告に記録するスレッドの役割 */
    enum class CrashThreadRole : uint8_t
    {
        Game = 0,
        Render = 1
    };

    inline constexpr uint32_t CrashThreadRoleCount = 2;
    // ビューが多いシーンでも、GPU が処理中の 2 フレームと CPU が記録中の 1 フレームのパスを残す。
    inline constexpr uint32_t CrashPassHistoryCapacity = 1024;
    inline constexpr uint32_t CrashPassNameBytes = 40;

    // ApplicationProcessor.cpp の --job-workers の上限に合わせる。
    inline constexpr uint32_t CrashMaxJobWorkers = 256;
    // ワーカーが上限に達しても、ゲーム・描画・監視などのスレッドにさらに 256 枠を確保する。
    inline constexpr uint32_t CrashNonWorkerThreadReserve = 256;
    inline constexpr uint32_t CrashThreadNameTableSize = 512;
    static_assert(CrashThreadNameTableSize >= CrashMaxJobWorkers + CrashNonWorkerThreadReserve);

    inline constexpr uint32_t CrashThreadNameBytes = 32;

    /** @brief クラッシュ報告に載せるパス履歴の 1 項目 */
    struct CrashPassBreadcrumb
    {
        uint64_t Seq;
        uint64_t FrameNumber;
        /** @brief AllocateCrashGraphOrdinal が返した描画グラフの実行番号 */
        uint32_t GraphOrdinal;
        /** @brief グラフ内で GPU がパスを実行する順番 */
        uint32_t ExecutionOrder;
        char Name[CrashPassNameBytes];
    };

    static_assert(sizeof(CrashPassBreadcrumb) == 64);

    struct CrashThreadState
    {
        uint64_t FrameNumber;
        /** @brief ステージ名。未設定なら nullptr */
        const char* StageName;
    };

    void SetCrashThreadFrame(CrashThreadRole role, uint64_t frameNumber) noexcept;

    /**
     * @brief 指定した役割のステージ名を記録する
     *
     * ポインタをそのまま保持するため、文字列リテラルなどプログラムの終了まで
     * 有効な文字列だけを渡す。
     */
    void SetCrashThreadStage(CrashThreadRole role, const char* stageName) noexcept;

    CrashThreadState GetCrashThreadState(CrashThreadRole role) noexcept;

    /** @brief Game は "game"、Render は "render" を返す */
    const char* CrashThreadRoleToString(CrashThreadRole role) noexcept;

    /** @brief 描画グラフの実行ごとに、プロセス内で 1 から始まる通し番号を返す。 */
    uint32_t AllocateCrashGraphOrdinal() noexcept;

    /**
     * @brief 1 から始まる seq を原子的に発番して履歴へ書き、seq を返す
     *
     * graphOrdinal には AllocateCrashGraphOrdinal の戻り値を渡す。
     * executionOrder はそのグラフ内で GPU がパスを実行する順番で、記録したスレッドや発番順にはよらない。
     * 複数のスレッドから呼べる。name は 40 バイトの領域へ写し、ポインタは保持しない。
     * GPU のチェックポイントには同じ seq を渡す。
     */
    uint64_t RecordCrashPass(uint64_t frameNumber, uint32_t graphOrdinal, uint32_t executionOrder,
                             const char* name) noexcept;

    /** @brief 発番済みの最大の seq を返す。未発番なら 0 */
    uint64_t GetCrashPassHead() noexcept;

    /** @brief 指定の項目を写す。周回で上書きされた場合や書き込み中は false を返す */
    bool ReadCrashPass(uint64_t seq, CrashPassBreadcrumb& out) noexcept;

    /** @brief 新しい方から完全な項目を最大 maxCount 件集め、seq の昇順に out へ並べて件数を返す */
    uint32_t CopyRecentCrashPasses(CrashPassBreadcrumb* out, uint32_t maxCount) noexcept;

    /**
     * @brief スレッド名を登録する。同じ ID の名前は上書きし、表が満杯なら新しい ID は登録しない
     *
     * 同じ ID への登録が重なると、書き手は 1 人ずつ順に名前を書き込む。
     * 複数の名前が混ざることはなく、最後に書き終えた名前が丸ごと残る。
     */
    void RegisterCrashThreadName(uint32_t threadId, const char* name) noexcept;

    bool FindCrashThreadName(uint32_t threadId, char* out, uint32_t outBytes) noexcept;

} // namespace NorvesLib::Core::Diagnostics

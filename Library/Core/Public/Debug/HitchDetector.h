#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Debug/FrameStatsHistory.h"
#include "Debug/FrameTimeline.h"
#include "Thread/ConditionVariable.h"
#include "Thread/Thread.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Debug
{
    /** @brief 単発の長いフレーム（ヒッチ）を判定するための設定 */
    struct HitchDetectorSettings
    {
        /** @brief 直近のフレーム時間の中央値に掛ける倍率 */
        float MedianScale = 2.0f;
        /** @brief フレームの予算に掛ける倍率 */
        float BudgetScale = 1.5f;
        /** @brief 判定に使う閾値の下限（ミリ秒） */
        float MinimumMs = 20.0f;
        /** @brief フレームの予算（ミリ秒）。0 以下なら予算を使わない */
        float FrameBudgetMs = 0.0f;
        /** @brief 中央値を求める直近のフレーム数（1～600） */
        uint32_t WindowFrames = 60u;
        /** @brief 初期化後にヒッチとして数えない有効なフレーム数（0～100000） */
        uint32_t StartupFrames = 120u;
    };

    /**
     * @brief UTF-8 の JSON から設定を更新する。解析に失敗した場合は設定を変えずに false を返す。
     * 不正な項目は元の値を保ち、理由を outError に追記する。frame_ms の省略時と null 指定時は予算を無効にする。
     */
    bool ParseHitchDetectorSettings(const char* utf8, size_t length, HitchDetectorSettings& inOutSettings,
                                    Core::Container::String* outError = nullptr);
    /** @brief 資産の Config/perf_budget.json を読む。ファイルがない場合や読み込みに失敗した場合は false を返す */
    bool LoadHitchDetectorSettings(HitchDetectorSettings& inOutSettings);

    /** @brief 判定するフレームの計測値と除外の印 */
    struct HitchFrameInput
    {
        /** @brief 計測したフレームの番号 */
        uint64_t FrameNumber = 0u;
        /** @brief フレーム時間（ミリ秒） */
        float FrameMs = 0.0f;
        /** @brief FrameStatsFlags の除外の印と原因のラベルの組み合わせ */
        uint32_t Flags = 0u;
        /** @brief このフレームの GameThread でヒッチの報告（タイムラインの切り出し・上位区間の集計・ログ・書き出しの依頼）にかかった時間（ミリ秒）。FrameMs に含まれる */
        float DiagnosticOverheadMs = 0.0f;
    };

    /** @brief 1 フレームのヒッチ判定結果 */
    struct HitchEvaluation
    {
        /** @brief 除外されず、フレーム時間が閾値を超えたか */
        bool bHitch = false;
        /** @brief 起動直後または除外の印によりヒッチとして数えなかったか */
        bool bSuppressed = false;
        /** @brief 報告時間を引いたフレーム時間が正の有限値だったか */
        bool bEvaluated = false;
        /** @brief 判定に使った閾値（ミリ秒）。比較しなかった場合は 0 */
        float ThresholdMs = 0.0f;
        /** @brief 今回の値を加える前の中央値（ミリ秒）。比較しなかった場合は 0 */
        float BaselineMedianMs = 0.0f;
    };

    /** @brief 直近のフレーム時間と予算を基準にヒッチを検出する */
    class HitchDetector
    {
    public:
        /** @brief 設定を適用し、履歴と件数を初期化する */
        void Configure(const HitchDetectorSettings& settings);
        /** @brief 現在の設定を返す */
        const HitchDetectorSettings& GetSettings() const;
        /** @brief 設定を保ったまま履歴と件数を初期化する */
        void Reset();
        /** @brief 直前までの履歴で判定し、中央値の対象にする値を履歴に加える */
        HitchEvaluation Evaluate(const HitchFrameInput& frame);
        /** @brief 初期化後のヒッチの件数を返す */
        uint64_t GetHitchCount() const;
        /** @brief 除外したものを含め、初期化後に正の有限値を受け取った件数を返す */
        uint64_t GetEvaluatedFrameCount() const;

    private:
        /** @brief 現在の判定条件 */
        HitchDetectorSettings m_Settings;
        /** @brief 中央値を求めるフレーム時間のリング */
        Core::Container::VariableArray<float> m_Window;
        /** @brief リングが満杯になった後に上書きする最古の値の位置 */
        uint32_t m_NextIndex = 0u;
        /** @brief 検出したヒッチの件数 */
        uint64_t m_HitchCount = 0u;
        /** @brief 有効なフレーム時間を受け取った件数 */
        uint64_t m_EvaluatedFrameCount = 0u;
    };

    /** @brief 同じ名前の CPU 区間について、直下の子を除いた時間を全スレッドで合計した値 */
    struct HitchScopeTime
    {
        Core::Container::String Name;
        float SelfMs = 0.0f;
    };

    /** @brief 指定フレームの CPU 区間を、自分の時間の合計が長い順に最大 maxCount 件返す */
    void CollectTopHitchScopes(const FrameTimelineSnapshot& snapshot, uint64_t frameNumber, uint32_t maxCount,
                               Core::Container::VariableArray<HitchScopeTime>& out);

    /** @brief 両端を含むフレーム範囲の記録と、残した送信に対応する GPU の標本だけを残す */
    void FilterFrameTimelineSnapshot(FrameTimelineSnapshot& inOutSnapshot, uint64_t firstFrame, uint64_t lastFrame);

    /** @brief ヒッチを検出したフレームの判定値と処理時間（ミリ秒） */
    struct HitchReport
    {
        uint64_t FrameNumber = 0u;
        float FrameMs = 0.0f;
        float ThresholdMs = 0.0f;
        float BaselineMedianMs = 0.0f;
        float GameThreadMs = 0.0f;
        bool bGameThreadMsValid = false;
        float RenderThreadMs = 0.0f;
        bool bRenderThreadMsValid = false;
        float GPUMs = 0.0f;
        bool bGPUMsValid = false;
        /** @brief 最も長い GPU パスの名前。未着なら空 */
        Core::Container::String TopGPUPassName;
        float TopGPUPassMs = 0.0f;
        /** @brief 原因を示す FrameStatsFlags のラベル */
        uint32_t Flags = 0u;
        /** @brief 自分の時間が長い順に並べた区間。先頭が支配的な区間 */
        Core::Container::VariableArray<HitchScopeTime> TopScopes;
        /** @brief 書き出しを依頼したファイルのパス。依頼していなければ空 */
        Core::Container::String DumpPath;
    };

    /** @brief 計測値、上位 5 区間、原因のラベル、書き出し先を 1 件の警告にまとめる */
    void LogHitchReport(const HitchReport& report);

    /** @brief ヒッチのフレームまでの直近 3 フレームを専用スレッドで Chrome trace に書き出す */
    class HitchDumpWriter
    {
    public:
        HitchDumpWriter() = default;
        /** @brief 受け付けた書き出しをすべて終えて停止する */
        ~HitchDumpWriter();

        /** @brief 書き出しを開始する。すでに動作中なら出力先を変えずに true を返す */
        bool Start(const Core::Container::String& directory);
        /** @brief 新しい依頼の受付を止め、残った書き出しとスレッドの終了を待つ */
        void Stop();
        /** @brief 書き出しを受け付けているか */
        bool IsRunning() const;
        /**
         * @brief 写しを受け付けた場合は予定のパスを返す。停止中は待たずに false を返す。
         * @param bWaitForSpace 4 件待ちの場合、終了時だけ空きを待つ。通常は依頼を破棄する。
         */
        bool Enqueue(uint64_t frameNumber, FrameTimelineSnapshot&& snapshot, Core::Container::String* outPath = nullptr,
                     bool bWaitForSpace = false);

    private:
        struct DumpRequest
        {
            uint64_t FrameNumber = 0u;
            FrameTimelineSnapshot Snapshot;
            Core::Container::String Path;
        };

        void Run();

        // 開始と停止を直列化する。終了を待つ間も列のロックは取らない。
        Thread::Mutex m_LifecycleMutex;
        Thread::Thread m_Thread;
        mutable Thread::Mutex m_Mutex;
        Thread::ConditionVariable m_Wake;
        Thread::ConditionVariable m_SpaceAvailable;
        Core::Container::String m_Directory;
        Core::Container::Queue<DumpRequest> m_Queue;
        bool m_bRunning = false;
        bool m_bWarnedFull = false;
    };
} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS

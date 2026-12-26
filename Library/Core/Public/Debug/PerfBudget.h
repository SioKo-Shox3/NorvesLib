#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Container/Containers.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Debug
{
    /** @brief 名前が完全に一致する描画パスの GPU 時間の予算 */
    struct PerfPassBudget
    {
        Core::Container::String Name;
        float Ms = 0.0f;
    };

    /** @brief 時間はミリ秒、ビデオメモリは MB（1024 × 1024 バイト）。0 は予算なし */
    struct PerfBudgetSettings
    {
        float FrameMs = 0.0f;
        float GPUMs = 0.0f;
        float GameThreadMs = 0.0f;
        float RenderThreadMs = 0.0f;
        float VideoMemoryMB = 0.0f;
        Core::Container::VariableArray<PerfPassBudget> Passes;
        /** @brief 予算を決めたシーンの控え。判定には使わない */
        Core::Container::String Scene;
    };

    /**
     * @brief UTF-8 の JSON から設定を読み替える。不正な項目は無効にし、理由を outError に追記する。
     * 64 KiB を超えるか、JSON オブジェクトとして読めなければ、設定を変えずに false を返す。
     */
    bool ParsePerfBudgetSettings(const char* utf8, size_t length, PerfBudgetSettings& outSettings,
                                 Core::Container::String* outError = nullptr);
    /** @brief Config/perf_budget.json を読む。ファイルがなければ予算をすべて無効にして false を返す */
    bool LoadPerfBudgetSettings(PerfBudgetSettings& outSettings);

    /** @brief 個別に予算を判定する項目 */
    enum class PerfBudgetItem
    {
        Frame,
        GPU,
        GameThread,
        RenderThread,
        VideoMemory,
        Pass
    };

    /** @brief 違反に入ってから解除されるまでの記録。値の単位は設定と同じ */
    struct PerfBudgetViolation
    {
        PerfBudgetItem Item = PerfBudgetItem::Frame;
        Core::Container::String PassName;
        /** @brief p95 と比較した設定値 */
        float Budget = 0.0f;
        float EntryP95 = 0.0f;
        /** @brief 違反中に窓内の計測が 20 件以上あったフレームでの p95 の最大値 */
        float MaxP95 = 0.0f;
        uint64_t FirstFrameNumber = 0u;
        /** @brief 違反中は窓内の件数にかかわらず最後に計測したフレーム、解除後は解除したフレーム */
        uint64_t LastFrameNumber = 0u;
        bool bActive = false;
    };

    /** @brief GameThread 専用の性能予算の判定器。内部で同期しない */
    class PerfBudgetChecker
    {
    public:
        /** @brief 設定を適用し、標本と判定、違反の記録を消す */
        void Configure(const PerfBudgetSettings& settings);
        const PerfBudgetSettings& GetSettings() const;
        /** @brief 設定を保って初期状態に戻す */
        void Reset();

        /** @brief パス以外の標本を加え、p95 を予算と比較する。VideoMemory は MB で渡す */
        void AddSample(PerfBudgetItem item, uint64_t frameNumber, float value);
        /** @brief 予算のあるパスの GPU 時間を加える */
        void AddPassSample(const Core::Container::String& passName, uint64_t frameNumber, float gpuMs);
        /** @brief 全項目とパスの窓を最新の確定フレームまで進め、標本がなくても解除を判定する */
        void AdvanceToFrame(uint64_t frameNumber);
        /** @brief 除外の印が確定した後、進行中のフレームの使用量を予算判定に加える */
        void AddVideoMemorySample(uint64_t frameNumber, uint64_t usageBytes);
        /** @brief ヒープと設定の小さい方を上限に、使用量の警告を更新する */
        void UpdateVideoMemoryWarning(uint64_t frameNumber, uint64_t usageBytes, uint64_t heapBudgetBytes);

        bool IsVideoMemoryNearLimit() const;
        /** @brief Pass ではいずれかのパスが違反中かを返す */
        bool IsViolating(PerfBudgetItem item) const;
        bool IsPassViolating(const Core::Container::String& passName) const;
        const Core::Container::VariableArray<PerfBudgetViolation>& GetViolations() const;
        /** @brief 記録の上限を超えて捨てた分も含む、違反に入った回数 */
        uint64_t GetTotalViolationCount() const;

    private:
        /** @brief 判定するフレームを含む直近 60 フレーム。欠測も 1 フレームと数える */
        static constexpr uint32_t WindowFrames = 60u;
        /** @brief 違反の開始と MaxP95 の更新に必要な窓内の最少計測件数。解除は 20 件未満でも判定する */
        static constexpr uint32_t MinSamplesForEntry = WindowFrames / 3u;
        /**
         * @brief 開始と解除の割合は、どちらも窓内で計測できたフレーム数を分母とする。
         * 計測が 20 件以上あり p95 が予算を超えたフレームが 3/4 以上で、今回も両条件を満たせば違反に入る。
         * 件数を問わず p95 が予算を超えたフレームが 1/4 以下で、窓内に予算以下の計測値があれば解除する。
         * 計測がないフレームでも解除を判定し、窓内の計測が 0 件になれば解除する。
         */
        static constexpr uint32_t RatioDenominator = 4u;
        static constexpr uint32_t EnterNumerator = 3u;
        static constexpr uint32_t ExitNumerator = 1u;
        static constexpr size_t MaxViolations = 256u;

        /** @brief 計測値と、そのフレームの窓で求めた p95 の超過判定 */
        struct FrameSample
        {
            uint64_t FrameNumber = 0u;
            float Value = 0.0f;
            bool bValid = false;
            /** @brief 解除の判定用。計測件数にかかわらず p95 が予算を超えた */
            bool bP95Exceeded = false;
            /** @brief 開始の判定用。計測が 20 件以上あり、p95 が予算を超えた */
            bool bP95ExceededForEntry = false;
        };

        /** @brief 項目またはパスごとに、同じフレームの標本と超過判定を一緒に保つ */
        struct History
        {
            FrameSample Samples[WindowFrames] = {};
            uint64_t LatestSampleFrame = 0u;
            /** @brief 記録の上限に達しても、違反中かどうかは独立して保持する */
            bool bViolating = false;
            size_t ViolationIndex = MaxViolations;
        };

        struct ItemState
        {
            PerfBudgetItem Item;
            Core::Container::String Name;
            float Budget;
            History Window;
        };

        /** @brief 標本がないときは解除だけを判定する */
        void Evaluate(ItemState& state, uint64_t frameNumber, const float* value);
        void EndViolation(ItemState& state, uint64_t frameNumber);

        PerfBudgetSettings m_Settings;
        Core::Container::VariableArray<ItemState> m_Items;
        Core::Container::VariableArray<ItemState> m_Passes;
        uint64_t m_LastCompletedFrame = 0u;
        Core::Container::VariableArray<PerfBudgetViolation> m_Violations;
        uint64_t m_TotalViolationCount = 0u;
        bool m_bVideoMemoryNearLimit = false;
    };

    struct HitchReport;
    struct VideoMemoryBreakdown;

    /** @brief 性能報告を書き出す時点の実行環境と累計 */
    struct PerfReportInfo
    {
        Core::Container::String Configuration;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        bool bVSync = false;
        uint64_t TickCount = 0u;
        uint64_t RenderedFrameCount = 0u;
        /** @brief シーン名が不明なら空 */
        Core::Container::String Scene;
        uint64_t HitchCount = 0u;
        uint64_t DroppedGPUTimingFrameCount = 0u;
        uint64_t DroppedRenderFrameTimingCount = 0u;
    };

    /** @brief GameThread 専用の性能報告。内部で同期せず、記録を開始するまで記憶領域を確保しない */
    class PerfReportRecorder
    {
    public:
        PerfReportRecorder();
        ~PerfReportRecorder();

        /** @brief 前の記録を破棄して開始する。出力先が空なら停止する */
        void Start(const Core::Container::String& outputPath);
        bool IsActive() const;
        /** @brief 記録を停止し、標本とヒッチを解放する */
        void Reset();

        /** @brief 各項目と各パスに、直近 100000 件の有限かつ非負の時間を残す */
        void AddFrameMs(float ms);
        void AddGameThreadMs(float ms);
        void AddRenderThreadMs(float ms);
        void AddGPUMs(float ms);
        void AddPassMs(const Core::Container::String& passName, float ms);
        /** @brief 最初の 1000 件の詳細を残し、以降は件数だけを数える */
        void AddHitch(const HitchReport& report);

        /** @brief 記録を保ったまま JSON を保存する。停止中または保存に失敗した場合は false を返す */
        bool Write(const PerfReportInfo& info, const PerfBudgetChecker& checker, const VideoMemoryBreakdown& memory);

    private:
        struct Recording;
        Core::Container::TUniquePtr<Recording> m_Recording;
    };
}

#endif

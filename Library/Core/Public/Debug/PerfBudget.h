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
        /** @brief 倍率を掛ける前の予算 */
        float Budget = 0.0f;
        float EntryP95 = 0.0f;
        float MaxP95 = 0.0f;
        uint64_t FirstFrameNumber = 0u;
        /** @brief 継続中は最後に判定したフレーム、解除後は解除したフレーム */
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

        /** @brief パス以外の標本を加え、p95 を予算の limitScale 倍と比較する。VideoMemory は MB で渡す */
        void AddSample(PerfBudgetItem item, uint64_t frameNumber, float value, float limitScale = 1.0f);
        /** @brief 予算のあるパスの GPU 時間を加える */
        void AddPassSample(const Core::Container::String& passName, uint64_t frameNumber, float gpuMs);
        /** @brief パスの受け渡しをフレームごとに締め切り、60 フレーム連続で欠けたパスの判定を消す */
        void EndPassSamples(uint64_t frameNumber);
        /** @brief ヒープと設定の小さい方で警告し、設定の予算で違反を判定する */
        void UpdateVideoMemory(uint64_t frameNumber, uint64_t usageBytes, uint64_t heapBudgetBytes);

        bool IsVideoMemoryNearLimit() const;
        /** @brief Pass ではいずれかのパスが違反中かを返す */
        bool IsViolating(PerfBudgetItem item) const;
        bool IsPassViolating(const Core::Container::String& passName) const;
        const Core::Container::VariableArray<PerfBudgetViolation>& GetViolations() const;
        /** @brief 記録の上限を超えて捨てた分も含む、違反に入った回数 */
        uint64_t GetTotalViolationCount() const;

    private:
        /** @brief p95 を求める直近の標本数。実測の根拠がない仮の値 */
        static constexpr uint32_t SampleWindowSize = 60u;
        /** @brief 超過を数える直近の判定回数。実測の根拠がない仮の値 */
        static constexpr uint32_t DecisionWindowSize = 60u;
        /** @brief 違反に入る超過回数の下限。実測の根拠がない仮の値 */
        static constexpr uint32_t EnterCount = 45u;
        /** @brief 違反を解除する超過回数の上限。実測の根拠がない仮の値 */
        static constexpr uint32_t ExitCount = 15u;
        static constexpr uint32_t MissingPassFrames = 60u;
        static constexpr size_t MaxViolations = 256u;

        /** @brief 予算がある項目またはパスごとに持つ、標本と超過判定のリング */
        struct History
        {
            float Samples[SampleWindowSize] = {};
            bool Exceeded[DecisionWindowSize] = {};
            uint32_t SampleCount = 0u;
            uint32_t NextSample = 0u;
            uint32_t NextDecision = 0u;
            uint32_t ExceedCount = 0u;
            uint32_t MissingFrames = 0u;
            bool bReceived = false;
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

        void Evaluate(ItemState& state, uint64_t frameNumber, float value, float limitScale);
        void EndViolation(ItemState& state, uint64_t frameNumber);

        PerfBudgetSettings m_Settings;
        Core::Container::VariableArray<ItemState> m_Items;
        Core::Container::VariableArray<ItemState> m_Passes;
        /** @brief 分位の計算で標本の順序を変えないよう、全項目で使い回す作業領域 */
        Core::Container::VariableArray<float> m_Scratch;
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
} // namespace NorvesLib::Debug

#endif

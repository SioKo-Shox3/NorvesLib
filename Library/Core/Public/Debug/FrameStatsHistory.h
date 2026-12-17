#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Container/Containers.h"

#include <cstdint>

namespace NorvesLib::Debug
{
    /** @brief 履歴に残す、時間が確定したフレーム数の上限 */
    inline constexpr uint32_t FrameStatsHistoryCapacity = 300u;

    /** @brief フレームをヒッチ検出と分位計算から除く印と、原因を示すラベル */
    namespace FrameStatsFlags
    {
        /** @brief 起動直後のフレームを除く */
        inline constexpr uint32_t SuppressStartup = 1u << 0;
        /** @brief ロード中やシーンの組み立て中のフレームを除く */
        inline constexpr uint32_t SuppressLoading = 1u << 1;
        /** @brief 呼び出し側が指定したフレームを除く */
        inline constexpr uint32_t SuppressExplicit = 1u << 3;
        /** @brief 除外の判定に使うビットの範囲 */
        inline constexpr uint32_t SuppressMask = 0xFFu;
        /** @brief ストリーミングの読み込みが残っていた */
        inline constexpr uint32_t LabelStreaming = 1u << 8;
        /** @brief スケルタルアセットの読み込み待ちが残っていた */
        inline constexpr uint32_t LabelSkeletalPending = 1u << 9;
    } // namespace FrameStatsFlags

    /** @brief 1 フレーム内の同名パスをまとめた GPU 時間 */
    struct FrameStatsPassSample
    {
        /** @brief スナップショットの PassNames でパス名を引く添字 */
        uint32_t NameIndex = 0u;
        /** @brief 同名の区間の GPU 時間の合計（ミリ秒） */
        float GPUMs = 0.0f;
    };

    /** @brief フレーム時間からヒッチの報告時間を引く。負または非有限の報告時間は 0 とみなす */
    float FrameMsWithoutDiagnostics(float frameMs, float diagnosticOverheadMs);

    /** @brief GameThread の 1 フレームに対応する計測値 */
    struct FrameStatsRecord
    {
        /** @brief GameThread のフレーム番号 */
        uint64_t FrameNumber = 0u;
        /** @brief このフレームで送った描画パケットの番号 */
        uint64_t RenderFrameNumber = 0u;
        /** @brief 描画パケットを送信し、RenderFrameNumber が有効か */
        bool bHasRenderFrame = false;
        /** @brief Tick の入口から次の入口までの時間（ミリ秒） */
        float FrameMs = 0.0f;
        /** @brief このフレームの GameThread でヒッチの報告（タイムラインの切り出し・上位区間の集計・ログ・書き出しの依頼）にかかった時間（ミリ秒）。FrameMs に含まれる */
        float DiagnosticOverheadMs = 0.0f;
        /** @brief 次の Tick が始まり、FrameMs が確定したか */
        bool bFrameMsValid = false;
        /** @brief GameThread の処理時間（ミリ秒） */
        float GameThreadMs = 0.0f;
        /** @brief GameThread の処理時間を取得したか */
        bool bGameThreadMsValid = false;
        /** @brief RenderThread の処理時間（ミリ秒） */
        float RenderThreadMs = 0.0f;
        /** @brief RenderThread の処理時間と描画呼び出し回数を取得したか */
        bool bRenderThreadMsValid = false;
        /** @brief 描画呼び出し回数 */
        uint32_t DrawCallCount = 0u;
        /** @brief フレーム全体の GPU 時間（FrameGPU、ミリ秒） */
        float GPUMs = 0.0f;
        /** @brief フレーム全体の GPU 時間を取得したか */
        bool bGPUMsValid = false;
        /** @brief FrameGPU またはパスの GPU 時間を受け取り、その回の集計を終えたか */
        bool bGPUTimingsReceived = false;
        /** @brief 記録した GPU 時間をまだ呼び出し側に返していないか */
        bool bGPUTimingsUnread = false;
        /** @brief ビデオメモリの使用量（バイト） */
        uint64_t VideoMemoryUsedBytes = 0u;
        /** @brief ビデオメモリの使用量を取得したか */
        bool bVideoMemoryValid = false;
        /** @brief FrameStatsFlags の除外の印と原因のラベルの組み合わせ */
        uint32_t Flags = 0u;
        /** @brief FrameGPU を除くパスごとの GPU 時間。計測できたパスだけを記録する */
        Core::Container::VariableArray<FrameStatsPassSample> Passes;
    };

    /** @brief 有効な標本から求めた分位点。標本がなければ全項目が 0 */
    struct FrameStatsPercentiles
    {
        /** @brief 50 パーセンタイル */
        float P50 = 0.0f;
        /** @brief 95 パーセンタイル */
        float P95 = 0.0f;
        /** @brief 99 パーセンタイル */
        float P99 = 0.0f;
        /** @brief 計算に使った標本の数 */
        uint32_t SampleCount = 0u;
    };

    /** @brief 件数やバイト数を整数のまま集計した分位点。標本がなければ全項目が 0 */
    struct FrameStatsCountPercentiles
    {
        /** @brief 50 パーセンタイル */
        uint64_t P50 = 0u;
        /** @brief 95 パーセンタイル */
        uint64_t P95 = 0u;
        /** @brief 99 パーセンタイル */
        uint64_t P99 = 0u;
        /** @brief 計算に使った標本の数 */
        uint32_t SampleCount = 0u;
    };

    /** @brief 1 つのパスの集計結果 */
    struct FrameStatsPassSummary
    {
        /** @brief パスの名前 */
        Core::Container::String Name;
        /** @brief フレームごとの合計 GPU 時間の分位点（ミリ秒） */
        FrameStatsPercentiles GPUMs;
    };

    /** @brief 取得時点のフレーム履歴と集計結果の写し */
    struct FrameStatsHistorySnapshot
    {
        /** @brief 時間が確定した記録を古い順に並べたもの。集計から除いたフレームも含む */
        Core::Container::VariableArray<FrameStatsRecord> Frames;
        /** @brief FrameStatsPassSample の NameIndex に対応するパス名の表 */
        Core::Container::VariableArray<Core::Container::String> PassNames;
        /** @brief ヒッチの報告時間を引いた Tick の間隔の分位点（ミリ秒） */
        FrameStatsPercentiles FrameMs;
        /** @brief GameThread の処理時間の分位点（ミリ秒） */
        FrameStatsPercentiles GameThreadMs;
        /** @brief RenderThread の処理時間の分位点（ミリ秒） */
        FrameStatsPercentiles RenderThreadMs;
        /** @brief フレーム全体の GPU 時間の分位点（ミリ秒） */
        FrameStatsPercentiles GPUMs;
        /** @brief 描画呼び出し回数の分位点 */
        FrameStatsCountPercentiles DrawCallCount;
        /** @brief ビデオメモリ使用量の分位点（バイト） */
        FrameStatsCountPercentiles VideoMemoryUsedBytes;
        /** @brief 標本のあるパスを GPU 時間の P95 が大きい順に並べた一覧 */
        Core::Container::VariableArray<FrameStatsPassSummary> Passes;
        /** @brief GPU 計測の Mailbox が溢れて捨てたフレーム数の累計 */
        uint64_t DroppedGPUTimingFrameCount = 0u;
        /** @brief RenderThread の Mailbox が溢れて捨てた計測結果の累計 */
        uint64_t DroppedRenderFrameTimingCount = 0u;
    };

    /** @brief 直近のフレームの統計を保持する。内部で同期しないため GameThread だけで使う */
    class FrameStatsHistory
    {
    public:
        /** @brief 履歴とパス名の表、破棄数の累計を空にする */
        void Reset();
        /** @brief 新しい記録を開く。前の記録の時間が確定しなかった場合は、その場所を再利用する */
        FrameStatsRecord& PushFrame(uint64_t frameNumber);
        /** @brief GameThread のフレーム番号で探す。履歴になければ nullptr を返す */
        FrameStatsRecord* FindFrame(uint64_t frameNumber);
        /** @brief 送信済みの描画パケットの番号で探す。履歴になければ nullptr を返す */
        FrameStatsRecord* FindByRenderFrame(uint64_t renderFrameNumber);
        /** @brief 最新の記録を返す。履歴が空なら nullptr を返す */
        FrameStatsRecord* GetNewest();
        /** @brief 検索と GPU 時間の読み出しに使える件数を、進行中の 1 件も含めて返す */
        uint32_t GetCount() const;
        /** @brief 最古の記録を 0 として、GetCount() 未満の添字で記録を参照する */
        FrameStatsRecord& GetFromOldest(uint32_t index);
        const FrameStatsRecord& GetFromOldest(uint32_t index) const;
        /** @brief パス名を登録して同名なら同じ番号を返す。1024 件を超える新規名には UINT32_MAX を返し、一度だけ警告する */
        uint32_t InternPassName(const char* name);
        /** @brief InternPassName で登録したパス名を返す。番号が範囲外なら nullptr を返す */
        const Core::Container::String* FindPassName(uint32_t nameIndex) const;
        /** @brief 同じフレームの同名パスに GPU 時間を加算する。未登録の番号や FrameGPU は無視する */
        void AddPassSample(FrameStatsRecord& record, uint32_t nameIndex, float gpuMs);
        /** @brief 両方の Mailbox から受け取った破棄数をそれぞれ累計に加える */
        void AddDroppedCounts(uint64_t droppedGPUTimingFrames, uint64_t droppedRenderFrameTimings);
        /** @brief 時間が確定した記録を写し、除外の印がないフレームから項目ごとに有効な値を集計する */
        void BuildSnapshot(FrameStatsHistorySnapshot& outSnapshot) const;
        /** @brief 非有限値を取り除き、values を昇順に並べる。各分位点には百分率を掛けた件数を切り上げた順位の値を使う */
        static FrameStatsPercentiles ComputePercentiles(Core::Container::VariableArray<float>& values);

    private:
        /** @brief 最新の記録を 0 として、指定した件数だけ前の記録の添字を返す */
        uint32_t IndexFromNewest(uint32_t offset) const;

        /** @brief 最新の記録が次の Tick での時間確定を待っているか */
        bool HasOpenFrame() const;

        /** @brief 確定した履歴に加えて、進行中の 1 件を保持する */
        static constexpr uint32_t StorageCapacity = FrameStatsHistoryCapacity + 1u;
        FrameStatsRecord m_Frames[StorageCapacity] = {};
        /** @brief 次に書き込む位置 */
        uint32_t m_NextIndex = 0u;
        /** @brief 進行中の記録も含めて配列に書き込んだ件数（最大 StorageCapacity 件） */
        uint32_t m_Count = 0u;
        /** @brief 登録順のパス名 */
        Core::Container::VariableArray<Core::Container::String> m_PassNames;
        /** @brief パス名の上限を超えたことを警告済みか */
        bool m_bWarnedPassNameLimit = false;
        /** @brief GPU 計測で捨てたフレーム数の累計 */
        uint64_t m_DroppedGPUTimingFrameCount = 0u;
        /** @brief RenderThread で捨てた計測結果の累計 */
        uint64_t m_DroppedRenderFrameTimingCount = 0u;
    };
} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS

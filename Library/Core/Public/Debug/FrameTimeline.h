#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Container/Containers.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"

#include <cstdint>

namespace NorvesLib::Debug
{
    /** @brief スレッドごとのリングの件数(2 の累乗) */
    inline constexpr uint32_t FrameTimelineRingCapacity = 16384u;
    /** @brief 区間の名前を写すバイト数(NUL を含む) */
    inline constexpr uint32_t FrameTimelineNameBytes = 48u;
    /** @brief 区間のカテゴリを写すバイト数(NUL を含む) */
    inline constexpr uint32_t FrameTimelineCategoryBytes = 24u;
    /** @brief 既定で切り出すフレームの数 */
    inline constexpr uint32_t FrameTimelineDefaultFrameWindow = 240u;
    /** @brief 秒数で保持する範囲の上限 */
    inline constexpr double FrameTimelineMaxRetentionSeconds = 60.0;
    /** @brief フレームの境目の印のリングの件数(2 の累乗) */
    inline constexpr uint32_t FrameTimelineFrameMarkerCapacity = 1024u;
    /** @brief GPU の標本のリングの件数(2 の累乗) */
    inline constexpr uint32_t FrameTimelineGPUSampleCapacity = 16384u;
    /** @brief フレームの送信の印のリングの件数(2 の累乗) */
    inline constexpr uint32_t FrameTimelineGPUSubmitCapacity = 1024u;

    static_assert((FrameTimelineRingCapacity & (FrameTimelineRingCapacity - 1u)) == 0u, "リングの件数は 2 の累乗にする");
    static_assert((FrameTimelineFrameMarkerCapacity & (FrameTimelineFrameMarkerCapacity - 1u)) == 0u, "境目のリングの件数は 2 の累乗にする");
    static_assert((FrameTimelineGPUSampleCapacity & (FrameTimelineGPUSampleCapacity - 1u)) == 0u, "GPU の標本のリングの件数は 2 の累乗にする");
    static_assert((FrameTimelineGPUSubmitCapacity & (FrameTimelineGPUSubmitCapacity - 1u)) == 0u, "送信の印のリングの件数は 2 の累乗にする");

    /**
     * @brief CPU の区間 1 件
     *
     * 名前とカテゴリは固定長へ写す(NUL 終端。UTF-8 の文字の途中では切らない)。時刻は QueryPerformanceCounter の値。
     */
    struct FrameTimelineEvent
    {
        char Name[FrameTimelineNameBytes];
        char Category[FrameTimelineCategoryBytes];
        int64_t StartTicks;
        int64_t EndTicks;
        uint64_t FrameNumber;
    };

    /**
     * @brief フレームの境目の印(GameThread がフレームの入口で付ける)
     */
    struct FrameTimelineFrameMarker
    {
        uint64_t FrameNumber;
        int64_t BeginTicks;
    };

    /**
     * @brief GPU の区間の長さ 1 件(絶対時刻は持たない。ReadbackTicks は CPU が結果を受け取った時刻)
     *
     * GPUFrameNumber は描画パケットのフレーム番号(RenderPassGPUTiming::FrameNumber と同じ)で、
     * タイムラインのフレーム番号(GameThread の番号)とは別に数える。
     */
    struct FrameTimelineGPUSample
    {
        char Name[FrameTimelineNameBytes];
        uint64_t GPUFrameNumber;
        float DurationMs;
        int64_t ReadbackTicks;
    };

    /**
     * @brief フレームの送信の印(描画パケットのフレーム番号と、送信の直前の時刻の組)
     *
     * GPU の標本を同じ GPUFrameNumber の送信へ照合するのに使う。FrameNumber はタイムラインのフレーム番号(範囲の切り出し用)。
     */
    struct FrameTimelineGPUSubmit
    {
        uint64_t GPUFrameNumber;
        uint64_t FrameNumber;
        int64_t Ticks;
        uint32_t OsThreadId;
    };

    /**
     * @brief 1 スレッド分の切り出し
     */
    struct FrameTimelineThreadSnapshot
    {
        /** @brief OS のスレッドの番号(GetCurrentThreadId) */
        uint32_t OsThreadId = 0;
        /** @brief スレッドの名前(空なら分からない) */
        Core::Container::String Name;
        /** @brief 溢れや写しの間の上書きによる、切り出し範囲の欠落数。境での数え方は FrameTimeline を参照 */
        uint64_t DroppedCount = 0;
        /** @brief スレッドが終わったか */
        bool bRetired = false;
        /** @brief StartTicks の昇順、同じなら EndTicks の降順(親が子より先) */
        Core::Container::VariableArray<FrameTimelineEvent> Events;
    };

    /**
     * @brief タイムラインの切り出し
     */
    struct FrameTimelineSnapshot
    {
        int64_t TicksPerSecond = 0;
        /** @brief 切り出した範囲の最初と最後のフレーム番号 */
        uint64_t FirstFrame = 0;
        uint64_t LastFrame = 0;
        /** @brief 切り出した時刻の下限(QueryPerformanceCounter の値)。秒数の範囲では窓の始まり */
        int64_t RangeBeginTicks = 0;
        /** @brief 切り出した時刻の上限(QueryPerformanceCounter の値) */
        int64_t RangeEndTicks = 0;
        Core::Container::VariableArray<FrameTimelineThreadSnapshot> Threads;
        /** @brief 範囲内の境目(フレーム番号の昇順) */
        Core::Container::VariableArray<FrameTimelineFrameMarker> Frames;
        /** @brief 範囲内の送信の印(記録の順) */
        Core::Container::VariableArray<FrameTimelineGPUSubmit> GPUSubmits;
        /** @brief 範囲内の送信の印と同じフレーム番号の GPU の標本(記録の順) */
        Core::Container::VariableArray<FrameTimelineGPUSample> GPUSamples;
        /** @brief GPU の標本のリングが溢れて捨てた数 */
        uint64_t GPUDroppedCount = 0;
        /** @brief 回収の列の上限で解放し、目印を残したリングの切り出し範囲の欠落数(上書きで失った区間も含む) */
        uint64_t ReleasedDroppedCount = 0;
    };

    /**
     * @brief 切り出す範囲(直近の何フレームか、直近の何秒か)
     * 秒数の範囲は Snapshot が取得する時刻で終わり、始まりはその時刻から指定の秒数を引いた時刻。
     * 秒数は保持秒数以下、フレーム数は 240 以下。鍵の中で時刻とフレーム番号を取り、その後に読んだ
     * 各リングの Head より前で範囲に入る区間を対象にする。
     */
    struct FrameTimelineRange
    {
        enum class EKind : uint8_t
        {
            Frames,
            Seconds
        };

        EKind Kind = EKind::Frames;
        uint32_t FrameCount = FrameTimelineDefaultFrameWindow;
        double Seconds = 10.0;

        static FrameTimelineRange LastFrames(uint32_t frameCount);
        static FrameTimelineRange LastSeconds(double seconds);
    };

    namespace Detail
    {
        struct FrameTimelineRing;
        struct FrameTimelineThreadBindings;
    } // namespace Detail

    /**
     * @brief CPU の区間をスレッドごとのロックの無いリングへ積むタイムライン(開発ビルドだけ)
     *
     * 各スレッドは最初の書き込みで自分のリング(16384 件)を登録し、以後はロックを取らずに書く。
     * 確保は登録の時だけで、書き込みでは確保しない。溢れたら古いものから上書きする。
     * WriteScope はリング内のフレーム番号と終了時刻を単調にそろえる。欠落数はそれぞれの目印で求め、
     * 秒数の範囲では目印と最後に捨てた区間の終了時刻で絞る。
     * スレッドが終わると、そのスレッドが登録したすべてのインスタンスのリングは中身を残したまま回収の列へ移る。
     * 直近 240 フレームか、直近の保持秒数(最大 60 秒)の窓に区間が入るリングは使い回さない。
     * 秒数の保持の窓は、始まりを含む 4 ms の刻みから判定する。
     * 回収の列が上限を超えて窓の中の区間を手放すときは、後から欠落数を求めるために目印を残す。
     * 切り出し(Snapshot)は項目ごとの seqlock で、項目の中身は 8 バイトずつ atomic に読み書きする
     * (書き込みと読み取りが重なってもデータ競合にならない)。書き込み中・上書き中の項目は捨てる。
     * 欠落数の誤差は次の (a)〜(d) の 4 つで、これより正確に数えるためにリングごとの目印の表は増やさない。
     * 読み取りと書き込みが重ならなければ、(c) を除き、欠落数は範囲内の欠落と一致する。
     * (a)・(b)・(d) は読み取りと書き込みが重なったときだけ起こる。
     * - (a) 読み取り中に目印が書き換わり範囲の境を決められないリングは、範囲外で捨てた区間も数える(多く数える側)。
     * - (b) 時刻とフレーム番号を取った後に公開され、読み取った Head に含まれなかった区間は、
     *   取得した時刻より前に終わっていても書き出しと欠落数の対象から外れる。
     * - (c) 秒数の範囲の始まりを含む 4 ms の刻みで捨てた区間は、範囲外でも数えることがある
     *   (多く数える側。多いのはその刻みで捨てた区間の数まで)。読み書きが重ならなくても起こる。
     *   重ならないときは、その刻みで始まりより前に終わって捨てた区間が 2 件以上あり、
     *   始まり以降に終わって捨てた区間もあるときだけ起こる。読み書きが重なり、読み終わるまでに
     *   書き手がさらに上書きを進め、読み取った終了時刻が今回の切り出しで最後に捨てた区間の終了時刻より
     *   後になったときは、始まり以降に捨てた区間が無くても起こる。
     *   任意の始まりで正確に数えるには、捨てた区間すべての終了時刻が必要になる。
     *   確保を登録の時だけに限る固定長の記憶では、捨てた区間が増え続けても全件の終了時刻を保持することはできない。
     * - (d) 時刻とフレーム番号を取った後の書き込みでリングが一周し、取得した時刻を含む 4 ms の刻みの区間まで
     *   上書きされたときは、その刻みで捨てた区間のうち 2 件目以降を数えない(少なく数える側)。
     * シングルトンではない(StatsManager がメンバに持つ)。インスタンスの数に上限は無い。
     */
    class FrameTimeline
    {
    public:
        FrameTimeline();
        ~FrameTimeline();
        FrameTimeline(const FrameTimeline&) = delete;
        FrameTimeline& operator=(const FrameTimeline&) = delete;

        /** @brief 今の時刻(QueryPerformanceCounter) */
        static int64_t NowTicks();
        /** @brief 1 秒あたりの値(QueryPerformanceFrequency。1 回だけ引いて覚える) */
        static int64_t TicksPerSecond();

        /** @brief false の間は WriteScope・BeginFrame の印・WriteGPUSample・WriteGPUSubmit が何もしない */
        void SetEnabled(bool bEnabled);
        bool IsEnabled() const;

        /** @brief 保持の秒数を設定する。既定は 10 秒で、有限の正の値を受け付け、60 秒を上限とする */
        void SetRetentionSeconds(double seconds);

        /** @brief GameThread がフレームの入口で呼ぶ。今のフレーム番号を更新し、境目の印を付ける */
        void BeginFrame(uint64_t frameNumber);
        uint64_t GetCurrentFrame() const;

        /** @brief 呼んだスレッドの名前を付ける(OS の名前より優先する) */
        void SetCurrentThreadName(const char* name);
        /** @brief 呼んだスレッドのリングへ区間を書く(ロックを取らない) */
        void WriteScope(const char* name, const char* category, int64_t startTicks, int64_t endTicks);
        /** @brief GPU の区間の長さを書く(ReadbackTicks は今の時刻。gpuFrameNumber は描画パケットのフレーム番号) */
        void WriteGPUSample(uint64_t gpuFrameNumber, const char* name, float durationMs);
        /**
         * @brief 描画パケットのフレームを送信する直前に、そのフレーム番号と今の時刻を残す(呼んだスレッドの番号も残す)
         *
         * 書き出しは、この印の後にそのスレッドで終わった RT.Submit の区間の終わりを、同じ番号の GPU の区間の始まりに使う。
         */
        void WriteGPUSubmit(uint64_t gpuFrameNumber);

        /**
         * @brief range の範囲を切り出す(書き込みとは排他しない)
         * 鍵の中で時刻とフレーム番号を取り、その後に読んだ各リングの Head より前で範囲に入る区間を対象にする。
         * 秒数の範囲はこの時刻で終わり、始まりはこの時刻から指定の秒数を引いた時刻。
         */
        void Snapshot(const FrameTimelineRange& range, FrameTimelineSnapshot& outSnapshot) const;
        /** @brief 全スレッドで溢れと回収の列の上限での解放により失った区間の累計(解放時まで残っていた区間も含む) */
        uint64_t GetTotalDroppedCount() const;

    private:
        friend struct Detail::FrameTimelineThreadBindings;

        // スレッドの記録からリングを引き、無ければ登録して終了時のために記録する。
        Detail::FrameTimelineRing* AcquireCurrentThreadRing();
        // m_Mutex の中で同じ OS 番号の古いリングを回収し、呼んだスレッドのリングを登録する。
        Detail::FrameTimelineRing* RegisterCurrentThread();
        // スレッドの終了で、そのスレッドのリングを回収の列へ移す(登録簿の鍵の中から呼ばれる)
        void RetireRing(Detail::FrameTimelineRing* ring);
        // m_Mutex の中で生きたリングを回収の列へ移し、上限を超えた分を解放する。
        void RetireLiveRingLocked(size_t index, bool bOnOwnerThread);

        uint64_t m_InstanceId = 0;
        NorvesLib::Thread::Atomic<bool> m_bEnabled{true};
        NorvesLib::Thread::Atomic<uint64_t> m_CurrentFrame{0};

        // リングの登録・回収・切り出しを守る(書き込みは取らない)
        mutable NorvesLib::Thread::Mutex m_Mutex;
        double m_RetentionSeconds = 10.0;
        Core::Container::VariableArray<Core::Container::TUniquePtr<Detail::FrameTimelineRing>> m_LiveRings;
        // 終わったスレッドのリング(古いものが先)
        Core::Container::VariableArray<Core::Container::TUniquePtr<Detail::FrameTimelineRing>> m_RetiredRings;
        // 上限で区間を手放したリングの目印
        Core::Container::VariableArray<Core::Container::TUniquePtr<Detail::FrameTimelineRing>> m_ReleasedRings;
        // 使い回しまでに溢れた区間と、上限で解放したリングの全区間の累計
        uint64_t m_FreedDroppedCount = 0;

        // 境目の印・送信の印・GPU の標本を守る(どれも頻度が低い)
        mutable NorvesLib::Thread::Mutex m_SampleMutex;
        FrameTimelineFrameMarker m_FrameMarkers[FrameTimelineFrameMarkerCapacity] = {};
        uint64_t m_FrameMarkerHead = 0;
        FrameTimelineGPUSubmit m_GPUSubmits[FrameTimelineGPUSubmitCapacity] = {};
        uint64_t m_GPUSubmitHead = 0;
        Core::Container::VariableArray<FrameTimelineGPUSample> m_GPUSamples;
        uint64_t m_GPUSampleHead = 0;
    };

} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS

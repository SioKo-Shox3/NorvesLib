#pragma once

#include "Thread/Atomic.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Diagnostics
{
    inline constexpr uint32_t DiagnosticLogRingCapacity = 2048;
    inline constexpr uint32_t DiagnosticLogCategoryBytes = 24;
    inline constexpr uint32_t DiagnosticLogTextBytes = 208;
    inline constexpr uint32_t DiagnosticLogFloodLimitPerSecond = 30;
    inline constexpr uint32_t DiagnosticLogFloodTableSize = 64;

    enum DiagnosticLogFlags : uint8_t
    {
        DiagnosticLogFlagNone = 0,
        DiagnosticLogFlagTruncated = 1u << 0,
        DiagnosticLogFlagSuppressedSummary = 1u << 1
    };

    /**
     * @brief 診断ログを保持するリングのスロット。複数バイトの語はリトルエンディアン。
     *
     * 先頭からのバイト位置は Stamp が 0〜7、TimestampNs が 8〜15、ThreadId が 16〜19、
     * Level が 20、Flags が 21、Line が 22〜23、Category が 24〜47、Text が 48〜255。
     * Category と Text は NUL 終端の UTF-8 を先頭から 8 バイトずつ各語に詰める。
     */
    struct alignas(64) DiagnosticLogSlot
    {
        /** @brief 0 は未使用、index × 2 + 1 は書き込み中、index × 2 + 2 は書き込み済み */
        Thread::Atomic<uint64_t> Stamp;
        /** @brief steady_clock の時刻をナノ秒で保持する */
        Thread::Atomic<uint64_t> TimestampNs;
        Thread::Atomic<uint32_t> ThreadId;
        /** @brief Logging::LogLevel の値 */
        Thread::Atomic<uint8_t> Level;
        Thread::Atomic<uint8_t> Flags;
        Thread::Atomic<uint16_t> Line;
        /** @brief 収まる長さに切り詰めた NUL 終端のカテゴリ */
        Thread::Atomic<uint64_t> Category[DiagnosticLogCategoryBytes / 8];
        /** @brief 収まる長さに切り詰めた NUL 終端の本文 */
        Thread::Atomic<uint64_t> Text[DiagnosticLogTextBytes / 8];
    };

    static_assert(sizeof(DiagnosticLogSlot) == 256);

    /** @brief 読み手へ渡す診断ログの写し */
    struct DiagnosticLogRecord
    {
        uint64_t Index;
        uint64_t TimestampNs;
        uint32_t ThreadId;
        uint8_t Level;
        uint8_t Flags;
        uint16_t Line;
        char Category[DiagnosticLogCategoryBytes];
        char Text[DiagnosticLogTextBytes];
    };

    /**
     * @brief 診断ログを 1 行積む。リングへの書き込みではヒープもロックも使わない
     *
     * floodKey には書式文字列のポインタを整数に変換して渡す。キーが 0 の場合、表の排他を取れたときは
     * 本文に頻度制限をかけず、取れなかったときは取り合いの枠で数える。
     * 頻度制限の表（64 枠と共有のあふれ枠）は Thread::Atomic を使った短い排他で守る。
     * 排他は休止を挟まず最大 1024 回試す。
     * 表では同じ書式を 1 秒に 30 件まで通す。今の秒に使われた枠は追い出さず、同じ秒に 64 を超える書式が
     * 来て表に入らない分は、共有のあふれ枠で合わせて 1 秒に 30 件まで通す。
     * 窓が変わった後に表の排他を最初に取った書き込み（キー 0 の書き込みも含む）が、窓の過ぎた全部の枠
     * （表の 64 枠・あふれ枠・取り合いの枠）の省略をまとめて控え、排他を解いてから省略があった枠ごとに 1 行書く。
     *
     * 排他を取れなかった書き込みは、キー 0 も含めて共有の取り合いの枠で 1 秒に 30 件まで通し、
     * 超えた分は省略として数える。取り合いのあった秒は、表と取り合いの枠を合わせて
     * キー 0 以外の 1 つの書式が最大 60 件通ることがある。
     * 取り合いの枠は、窓の秒と受けた件数（通した分と省略した分の合計）を 1 つの原子の値に詰め、
     * 窓を進めた 1 回の CAS だけが、更新前の値から前の窓の省略件数を取り出す。
     * 排他を取れなかった書き込みが控えるのは取り合いの枠の省略だけで、表の 64 枠とあふれ枠の省略は枠に残し、
     * 次に表の排他を取った書き込みが控える。そのため省略の行は、取り合った書き込みの本文より後に出ることがあり、
     * その間に落ちると省略の数が枠に残ったまま行にならないことがある。
     * 省略の行について保証するのは、省略の数を失わないこと・同じ省略を 2 回書かないこと・
     * 別の窓の分として書かないことの 3 つだけ。
     * 省略の行を作れなかった場合や、別の枠に書き直しても書けなかった場合は、
     * その省略件数が GetDiagnosticLogSuppressedUnwritten() の累計に残る。
     * 排他の取り合いは、この関数を Logger を通さずに複数のスレッドから同時に呼ぶときだけ起きる
     * （Logger は m_sinkMutex の下で sink を直列に呼ぶ）。
     * クラッシュ報告の書き手は表に触らない。
     *
     * @return 本文を書いたら true。頻度制限やリングの枠の取り合いで書けなければ false
     */
    bool WriteDiagnosticLog(uint8_t level, const char* category, uint32_t line, uint32_t threadId,
                            uint64_t floodKey, const char* text, size_t textLength) noexcept;

    /** @brief 発番済みの件数を返す。この値が次に発番する index になる */
    uint64_t GetDiagnosticLogHead() noexcept;

    /** @brief 発番済みの件数が容量を超えていればその差を、そうでなければ 0 を返す */
    uint64_t GetDiagnosticLogOldestIndex() noexcept;

    /**
     * @brief Stamp を読み取りの前後で確かめ、書き終わった完全な項目だけを写す
     * @return 項目を写せた場合は true、周回による上書きや書き込み中の場合は false
     */
    bool ReadDiagnosticLog(uint64_t index, DiagnosticLogRecord& out) noexcept;

    /** @brief 頻度制限で捨てたログの累計を返す */
    uint64_t GetDiagnosticLogSuppressedTotal() noexcept;

    /**
     * @brief 頻度制限で省略した件数のうち、省略の行を記録できなかった件数の累計を返す。
     * 省略の文を作れなかった分と、リングの枠数と同じ回数まで別の枠に書き直しても書けなかった分を含む。
     */
    uint64_t GetDiagnosticLogSuppressedUnwritten() noexcept;

    /** @brief 書き手と同じ時計の現在値を返す。読み手が相対時刻を計算するときに使う */
    uint64_t GetDiagnosticLogTimestampNs() noexcept;

} // namespace NorvesLib::Core::Diagnostics

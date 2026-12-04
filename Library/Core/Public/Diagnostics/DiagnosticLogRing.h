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
     * floodKey には書式文字列のポインタを整数に変換して渡す。0 なら頻度制限の表を経由せず書く。
     * 頻度制限の表（64 枠と共有のあふれ枠）は Thread::Atomic を使った短い排他で守る。
     * 待ちは最大およそ 100 ms。待ちきれずに省略した分は、次に排他を取った呼び出しが 1 行にまとめる。
     * 同じ書式は 1 秒に 30 件まで通す。今の秒に使われた枠は追い出さず、満杯の間に表に入らない書式は
     * あふれ枠で合わせて 1 秒に 30 件まで通す。枠より古い秒は現在の窓で数える。
     * 窓が過ぎた枠の省略は、次に排他を取った呼び出しが枠ごとに 1 行書く。
     * 一度に控えるのは 8 枠までで、残りは後続の呼び出しが拾う。クラッシュ報告の書き手は表に触らない。
     *
     * @return 本文を書いたら true。頻度制限、表の排他の待ち切れ、リングの枠の取り合いで書けなければ false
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

    /** @brief 書き手と同じ時計の現在値を返す。読み手が相対時刻を計算するときに使う */
    uint64_t GetDiagnosticLogTimestampNs() noexcept;

} // namespace NorvesLib::Core::Diagnostics

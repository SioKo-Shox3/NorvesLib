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

    /** @brief 診断ログを保持するリングのスロット */
    struct alignas(64) DiagnosticLogSlot
    {
        /** @brief 0 は未使用、index × 2 + 1 は書き込み中、index × 2 + 2 は書き込み済み */
        Thread::Atomic<uint64_t> Stamp;
        /** @brief steady_clock の時刻をナノ秒で保持する */
        uint64_t TimestampNs;
        uint32_t ThreadId;
        /** @brief Logging::LogLevel の値 */
        uint8_t Level;
        uint8_t Flags;
        uint16_t Line;
        /** @brief 収まる長さに切り詰めた NUL 終端のカテゴリ */
        char Category[DiagnosticLogCategoryBytes];
        /** @brief 収まる長さに切り詰めた NUL 終端の本文 */
        char Text[DiagnosticLogTextBytes];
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
     * @brief ヒープもロックも使わず、診断ログを 1 行積む
     *
     * floodKey には書式文字列のポインタなど、呼び出し箇所ごとに一意の値を渡す。
     * 0 なら頻度制限をかけない。同じキーで 1 秒に 30 件を超えた分は捨てて数え、
     * 次の窓の最初の 1 件の前に「省略 N 件」の行を入れる。
     *
     * @return 書いたら true、頻度制限で捨てたら false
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

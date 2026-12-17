#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Debug/FrameStatsHistory.h"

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
    };

    /** @brief 1 フレームのヒッチ判定結果 */
    struct HitchEvaluation
    {
        /** @brief 除外されず、フレーム時間が閾値を超えたか */
        bool bHitch = false;
        /** @brief 起動直後または除外の印によりヒッチとして数えなかったか */
        bool bSuppressed = false;
        /** @brief フレーム時間が正の有限値だったか */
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
} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS

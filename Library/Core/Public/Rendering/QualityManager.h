#pragma once

#include "Container/UnorderedMap.h"
#include "Container/UnorderedSet.h"
#include "Debug/DebugConfig.h"
#include "Rendering/DynamicResolutionController.h"
#include "Rendering/QualitySettings.h"
#include "Thread/Atomic.h"

namespace NorvesLib::Core::Asset
{
    class AssetFileReader;
}

namespace NorvesLib::Core::Rendering
{
    // 表を読み込むたびに前回の警告とエラーを消す。
    struct QualityTierTableReport
    {
        Container::VariableArray<Container::String> Warnings;
        Container::String Error; // 空でなければ表を使えず、組み込みの既定値に戻した。
    };

    // 資産が読めないときや、項目が欠けたときに使うティアごとの既定値。
    QualityTierTable MakeDefaultQualityTierTable();

    // JSON や表の構造が不正なら既定の表を返し、戻り値を false にする。警告だけなら true。
    bool ParseQualityTierTable(const Container::String& json, QualityTierTable& outTable, QualityTierTableReport* report);

    // 下位のティアの品質が上位を超える項目ごとに警告を追加する。すべて順序どおりなら true。
    bool CheckQualityTierMonotonic(const QualityTierTable& table, QualityTierTableReport* report);

    inline constexpr const char* QualityTierTableAssetPath = "Config/quality_tiers.json";

    // 資産から読み込む。読み込めなければ既定の表を返し、戻り値を false にする。
    bool LoadQualityTierTable(const Asset::AssetFileReader& reader, QualityTierTable& outTable, QualityTierTableReport* report);

    // GEngine が所有し、描画品質の表と、要求されたティアと適用済みのティアを保持する。各関数は GameThread から呼ぶ。
    class QualityManager
    {
    public:
        QualityManager();

        // 読み込みに失敗したら既定の表に戻す。現在のティアと切り替えの保留状態は変えない。
        // 登録済みの全キーについて、値のないティアを登録時の既定値で補い、High ≥ Medium ≥ Low の順が崩れていれば警告する。
        bool LoadTable(const Asset::AssetFileReader& reader);
        const QualityTierTable& GetTable() const;

        // 起動時は呼び出し側が設定を直接渡すため、切り替えを保留しない。範囲外なら High にする。
        void SetInitialTier(QualityTier tier);

        // 切り替えを要求する。適用済みのティアを指定すると保留中の要求を取り消す。範囲外なら false を返す。
        bool SetTier(QualityTier tier);

        // RenderWorld::BeginFrame が描画スレッドと GPU の完了を待った後に呼ぶ。
        // 最後に要求されたティアを一度だけ取り出す。取り出したティアはこの時点で適用済みになる。
        bool ConsumePendingTier(QualityTier& outTier);
        bool HasPendingTier() const;

        // 描画に適用済みのティアを返す。
        QualityTier GetTier() const;
        // 最後に要求されたティアを返す。
        QualityTier GetRequestedTier() const;
        // 範囲外のティアには High の設定を返す。
        const QualityTierSettings& GetSettings(QualityTier tier) const;
        const QualityTierSettings& GetCurrentSettings() const;

        // 正の目標は全ティアに優先する。0 で表の値に戻す。
        void SetDynamicResolutionTargetOverride(float targetGpuMs);
        void SetDynamicResolutionAllowed(bool bAllowed);
        // パケットの確保前に、完了した標本をフレーム番号の昇順で渡す。ティアや表示設定の適用直後は空の配列を渡す。
        // 許可または目標がなければ 1.0 を返す。使える段が 1 つなら GPU 時間を集めず、その倍率を返す。
        float UpdateDynamicResolution(float displayScale, uint64_t nextFrameNumber,
                                      const Container::VariableArray<DynamicResolutionSample>& samples);
        bool IsDynamicResolutionActive() const;
        float GetDynamicResolutionTargetGpuMs() const;
        float GetDynamicResolutionSmoothedGpuMs() const;
        // 段の変更を決めた標本の時間。設定し直した直後は 0。
        float GetDynamicResolutionDecisionGpuMs() const { return m_DynamicResolutionDecisionGpuMs; }

        // 各機能が追加の設定を登録し、終了時に解除する。再登録すると既定値を上書きする。
        // 登録したキーについて、値のないティアを登録時の既定値で補い、High ≥ Medium ≥ Low の順が崩れていれば警告する。
        void RegisterExtraKnob(Identity key, float defaultValue);
        void UnregisterExtraKnob(Identity key);
        bool IsExtraKnobRegistered(Identity key) const;

        // 起動の終わり（各機能の登録が済んだ後）に呼ぶ。未登録のキーの値は GetExtraKnob が使わない。
        void ReportUnregisteredExtraKnobs() const;

        // 登録済みなら適用済みのティアの値を優先し、表になければ登録時の既定値を返す。未登録なら fallback を返す。
        float GetExtraKnob(Identity key, float fallback) const;

    private:
        void ConfigureDynamicResolution(float displayScale, float targetGpuMs, uint64_t nextFrameNumber);

        DynamicResolutionController m_DynamicResolution;
        float m_DynamicResolutionTargetOverride = 0.0f;
        float m_DynamicResolutionDisplayScale = 0.0f;
        float m_DynamicResolutionDecisionGpuMs = 0.0f;
        QualityTier m_DynamicResolutionTier = QualityTier::High;
        bool m_bDynamicResolutionAllowed = false;
        bool m_bDynamicResolutionConfigured = false;

        QualityTierTable m_Table;
        QualityTier m_RequestedTier = QualityTier::High;
        QualityTier m_AppliedTier = QualityTier::High;
        Thread::Atomic<bool> m_bPendingTier{false};
        Container::UnorderedMap<Identity, float, Identity::Hasher> m_ExtraKnobDefaults;

#if NORVES_ENABLE_LOGGING
        void WarnExtraKnobOrder(Identity key, float defaultValue) const;
        void WarnExtraKnobOrder() const;
        void WarnUnregisteredExtraKnobs(const QualityTierSettings& settings) const;
        void WarnUnregisteredExtraKnob(Identity key) const;
        mutable Container::UnorderedSet<Identity, Identity::Hasher> m_WarnedExtraKnobs;
#endif
    };
} // namespace NorvesLib::Core::Rendering

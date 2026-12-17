#pragma once

#include "Container/UnorderedMap.h"
#include "Container/UnorderedSet.h"
#include "Debug/DebugConfig.h"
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

    // 下位のティアの値が上位を超える項目ごとに警告を追加する。すべて順序どおりなら true。
    bool CheckQualityTierMonotonic(const QualityTierTable& table, QualityTierTableReport* report);

    inline constexpr const char* QualityTierTableAssetPath = "Config/quality_tiers.json";

    // 資産から読み込む。読み込めなければ既定の表を返し、戻り値を false にする。
    bool LoadQualityTierTable(const Asset::AssetFileReader& reader, QualityTierTable& outTable, QualityTierTableReport* report);

    // GEngine が所有し、描画品質の表と現在のティアを保持する。各関数は GameThread から呼ぶ。
    class QualityManager
    {
    public:
        QualityManager();

        // 読み込みに失敗したら既定の表に戻す。現在のティアと切り替えの保留状態は変えない。
        bool LoadTable(const Asset::AssetFileReader& reader);
        const QualityTierTable& GetTable() const;

        // 起動時は呼び出し側が設定を直接渡すため、切り替えを保留しない。範囲外なら High にする。
        void SetInitialTier(QualityTier tier);

        // 現在のティアを更新し、描画への適用を次のフレームまで保留する。範囲外なら false を返す。
        bool SetTier(QualityTier tier);

        // RenderWorld::BeginFrame で最後に指定されたティアを一度だけ取り出す。
        bool ConsumePendingTier(QualityTier& outTier);
        bool HasPendingTier() const;

        QualityTier GetTier() const;
        // 範囲外のティアには High の設定を返す。
        const QualityTierSettings& GetSettings(QualityTier tier) const;
        const QualityTierSettings& GetCurrentSettings() const;

        // 各機能が追加の設定を登録し、終了時に解除する。再登録すると既定値を上書きする。
        void RegisterExtraKnob(Identity key, float defaultValue);
        void UnregisterExtraKnob(Identity key);
        bool IsExtraKnobRegistered(Identity key) const;

        // 登録済みなら表の値を優先し、表になければ登録時の既定値を返す。未登録なら fallback を返す。
        float GetExtraKnob(Identity key, float fallback) const;

    private:
        QualityTierTable m_Table;
        QualityTier m_Tier = QualityTier::High;
        Thread::Atomic<bool> m_bPendingTier{false};
        Container::UnorderedMap<Identity, float, Identity::Hasher> m_ExtraKnobDefaults;

#if NORVES_ENABLE_LOGGING
        void WarnUnregisteredExtraKnob(Identity key) const;
        mutable Container::UnorderedSet<Identity, Identity::Hasher> m_WarnedExtraKnobs;
#endif
    };
} // namespace NorvesLib::Core::Rendering

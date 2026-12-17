#pragma once

#include "Rendering/QualitySettings.h"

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
} // namespace NorvesLib::Core::Rendering

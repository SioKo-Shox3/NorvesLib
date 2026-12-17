// 資産ビューアで使う骨格の線、数量、制約、表示色を入力データだけから求める。
#pragma once

#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Math/Vector4.h"

#include <cstdint>

namespace Game::GameModes
{
    struct AssetViewerBonePair
    {
        uint32_t Parent;
        uint32_t Child;
    };

    /// 根と不正な親を除き、子の添字順に線の両端を返す。
    void BuildAssetViewerBonePairs(
        NorvesLib::Core::Container::Span<const int32_t> parents,
        NorvesLib::Core::Container::VariableArray<AssetViewerBonePair>& out);

    struct AssetViewerCount
    {
        uint64_t Value = 0;
        bool bKnown = false;
    };

    /// 既知の 0 と未取得の値を区別する。未取得なら AssetViewerCount{} を使う。
    constexpr AssetViewerCount MakeAssetViewerCount(uint64_t value)
    {
        return {value, true};
    }

    struct AssetViewerTextureInput
    {
        uint64_t Key = 0; // 同じ画像には同じキーを指定する。0 は集計から除く。
        NorvesLib::Core::Container::String Label;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Depth = 1;
        uint32_t MipLevels = 1;
        uint32_t ArrayLayers = 1;
        NorvesLib::Core::Container::String FormatName;
        uint64_t EstimatedBytes = 0;
    };

    struct AssetViewerAssetInput
    {
        AssetViewerCount Vertices;
        AssetViewerCount Indices;
        AssetViewerCount Submeshes;
        AssetViewerCount MaterialSlots;
        AssetViewerCount Joints;
        AssetViewerCount MaxInfluences;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> ClipNames;
        NorvesLib::Core::Container::VariableArray<AssetViewerTextureInput> Textures;
        double LoadMilliseconds = -1.0; // 負なら記録なし。
    };

    struct AssetViewerAssetSummary
    {
        AssetViewerCount Triangles;
        AssetViewerCount Vertices;
        AssetViewerCount Submeshes;
        AssetViewerCount MaterialSlots;
        AssetViewerCount Joints;
        AssetViewerCount MaxInfluences;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> ClipNames;
        NorvesLib::Core::Container::VariableArray<AssetViewerTextureInput> Textures;
        uint64_t TextureBytes = 0;
        double LoadMilliseconds = -1.0;
    };

    /// インデックス数が 3 の倍数のときだけ三角形数を求め、画像ごとに最初の入力を残す。
    AssetViewerAssetSummary SummarizeAssetViewerAsset(const AssetViewerAssetInput& input);

    struct AssetViewerTotals
    {
        uint64_t AssetCount = 0;
        uint64_t Triangles = 0;
        uint64_t Vertices = 0;
        uint64_t TextureBytes = 0;
        bool bHasUnknown = false; // 三角形数か頂点数に未知の値があり、合計から除いた場合。
    };

    /// 複数の資産が同じ画像を使う場合も、その推定バイト数を一度だけ加算する。
    AssetViewerTotals SumAssetViewerTotals(
        NorvesLib::Core::Container::Span<const AssetViewerAssetSummary> summaries);

    inline constexpr uint64_t kAssetViewerMaxInfluences = 4;

    struct AssetViewerLimits
    {
        uint64_t MaxJoints;
        uint64_t MaxInfluences;
        uint64_t MaxMaterialSlots;
        uint64_t MaxSubmeshes;
    };

    /// 関節数には従来形式の上限を使う。資産の形式に応じて呼び出し側で変更できる。
    AssetViewerLimits GetAssetViewerDefaultLimits();

    enum class AssetViewerLimitKind : uint8_t
    {
        Joints,
        Influences,
        MaterialSlots,
        Submeshes
    };

    struct AssetViewerLimitViolation
    {
        AssetViewerLimitKind Kind;
        uint64_t Value;
        uint64_t Limit;
    };

    /// 既知の値が上限を超えた項目だけを返す。
    void CollectAssetViewerLimitViolations(
        const AssetViewerAssetSummary& summary, const AssetViewerLimits& limits,
        NorvesLib::Core::Container::VariableArray<AssetViewerLimitViolation>& out);
    const char* GetAssetViewerLimitLabel(AssetViewerLimitKind kind);

    enum class AssetViewerChannel : uint8_t
    {
        Color,
        Red,
        Green,
        Blue,
        Alpha
    };

    struct AssetViewerChannelParams
    {
        NorvesLib::Math::Vector4 Tint;
        NorvesLib::Math::Vector4 ChannelRow;
    };

    AssetViewerChannelParams MakeAssetViewerChannelParams(AssetViewerChannel channel);

    /// 板のシェーダーと同じ計算で、アルファを事前乗算する前の色を返す。
    NorvesLib::Math::Vector4 ApplyAssetViewerChannel(
        const NorvesLib::Math::Vector4& texel, const AssetViewerChannelParams& params);
    const char* GetAssetViewerChannelLabel(AssetViewerChannel channel);

    /// グループ名が fur または wet を含むか、ASCII の大文字と小文字を区別せずに調べる。
    bool IsAssetViewerTuningGroup(NorvesLib::Core::Container::StringView name);
} // namespace Game::GameModes

#pragma once

#include "Core/Public/Debug/DebugConfig.h"

// 骨格つき資産の確認用に、複数の読み込みと Entity への取り付けをまとめる。
// 確認用シーンは開発ビルドだけ（シーンの一覧と GameMode の登録と同じ条件）。
#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Math/GeometryTypes.h"
#include "Core/Public/Rendering/MaterialTypes.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"
#include "GameModes/AssetPreview/AssetViewerReloadPlan.h"

#include <cstddef>

namespace NorvesLib::Core
{
    class Entity;
    class SkeletalAssetRuntime;
    class SkeletalAssetResource;
    class AnimationClipResource;
}
namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;
}
namespace NorvesLib::Core::GameMode
{
    struct GameModeContext;
}
namespace NorvesLib::Core::ResourceIO
{
    class SkinnedMaterialBuilder;
}

namespace Game::GameModes
{
    /// 骨格つき資産 1 本の読み込みの結果。
    struct AssetPreviewSkeletalResult
    {
        NorvesLib::Core::Container::String Path; // 指定された論理パスをそのまま保持する。
        NorvesLib::Core::Container::TSharedPtr<NorvesLib::Core::SkeletalAssetResource> Asset;
        NorvesLib::Core::Container::TSharedPtr<NorvesLib::Core::AnimationClipResource> Clip;
        NorvesLib::Core::Container::String MissingReason; // 空なら欠けなし。資産はクリップが欠けても残す。
        NorvesLib::Math::AABB BindBounds = NorvesLib::Math::AABB::CreateInvalid();
        bool bParseRejected = false;
        double LoadMilliseconds = -1.0; // 負なら記録なし。
    };

    /// 解読で拒否された骨格資産の元の glTF を調べ直し、超えた制約があれば outKind に入れて真を返す。
    /// 制約以外の理由や、元のファイルを読めないときは偽。GameThread で同期に読むので、失敗した資産にだけ使う。
    bool DiagnoseAssetPreviewSkeletalLimit(const NorvesLib::Core::Container::String& path, AssetViewerLimitKind& outKind);

    /// GameThread で要求を出し、指定順の結果を保持する。runtime は Cancel まで借用する。
    class AssetPreviewSkeletalLoads final
    {
    public:
        AssetPreviewSkeletalLoads() = default;
        ~AssetPreviewSkeletalLoads();
        AssetPreviewSkeletalLoads(const AssetPreviewSkeletalLoads&) = delete;
        AssetPreviewSkeletalLoads& operator=(const AssetPreviewSkeletalLoads&) = delete;

        /// 前の要求を取り消して開始する。名前が空ならクリップを選択しない。
        void Start(NorvesLib::Core::SkeletalAssetRuntime& runtime,
                   const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& paths,
                   const NorvesLib::Core::Container::String& clipName);
        void FailAll(const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& paths,
                     const char* reason);
        /// 未配送の要求を取り消し、結果と runtime の借用を捨てる。
        void Cancel();
        /// 全件の結果が揃ったか。開始前と空の入力は true。
        bool IsComplete() const;
        /// 入力順の結果。未完の項目もあるため、利用前に IsComplete を確認する。
        const NorvesLib::Core::Container::VariableArray<AssetPreviewSkeletalResult>& GetResults() const;

    private:
        struct State;
        NorvesLib::Core::Container::TSharedPtr<State> m_State;
        NorvesLib::Core::Container::VariableArray<AssetPreviewSkeletalResult> m_EmptyResults;
    };

    /// ScopeRef で追跡する Entity に資産・材質・姿勢を設定する。
    /// 親を指定すると position を親からの相対位置として扱い、省略するとワールド位置として扱う。
    NorvesLib::Core::Component::SkinnedMeshComponent* AttachAssetPreviewSkeletal(
        NorvesLib::Core::GameMode::GameModeContext& ctx,
        NorvesLib::Core::ResourceIO::SkinnedMaterialBuilder& builder,
        const AssetPreviewSkeletalResult& result,
        NorvesLib::Core::Rendering::MaterialHandle fallbackMaterial,
        const NorvesLib::Math::Vector3& position,
        float timeSeconds,
        NorvesLib::Core::Entity* parent = nullptr);

    /// 資産内の添字でクリップを切り替え、指定時刻から再生または一時停止する。
    bool SelectAssetPreviewClip(
        NorvesLib::Core::Component::SkinnedMeshComponent& component,
        const NorvesLib::Core::SkeletalAssetResource& asset,
        size_t clipIndex,
        bool bPlaying, float timeSeconds);

    /// 表示中のクリップと再生設定を記録する。バインド姿勢ではクリップを選択していないものとする。
    AssetViewerPlaybackState CaptureAssetPreviewPlayback(
        const NorvesLib::Core::Component::SkinnedMeshComponent& component,
        const NorvesLib::Core::SkeletalAssetResource& asset);

    /// 新しい資産で同名のクリップを選び直す。復元できない場合はバインド姿勢に戻して偽を返す。
    bool RestoreAssetPreviewPlayback(
        NorvesLib::Core::Component::SkinnedMeshComponent& component,
        const NorvesLib::Core::SkeletalAssetResource& asset,
        const AssetViewerPlaybackState& state);

    /// 取り付けた資産の再生を止め、バインド姿勢に戻す。
    void ResetAssetPreviewBindPose(
        NorvesLib::Core::Component::SkinnedMeshComponent& component,
        const AssetPreviewSkeletalResult& result);

    /// 0 から数えた添字を名前の前に付け、空の名前は「（名前なし）」と表示する。
    NorvesLib::Core::Container::String MakeAssetPreviewClipLabel(
        size_t index, const NorvesLib::Core::Container::String& name);

    struct AssetPreviewClipEntry
    {
        size_t Index = 0; // 資産内の元の添字。
        NorvesLib::Core::Container::String Label;
    };

    /// 名前の重複や有無にかかわらず、資源がある全クリップの添字と表示名を元の添字順に返す。
    NorvesLib::Core::Container::VariableArray<AssetPreviewClipEntry> CollectAssetPreviewClips(
        const NorvesLib::Core::SkeletalAssetResource& asset);
} // namespace Game::GameModes

#endif

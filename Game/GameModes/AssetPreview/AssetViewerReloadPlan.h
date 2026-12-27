// 資産ビューアで再読み込みの進め方を決め、差し替え時に引き継ぐ状態を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Math/Vector3.h"

#include <cstddef>
#include <cstdint>

namespace Game::GameModes
{
    enum class AssetViewerReloadPhase : uint8_t
    {
        Idle,
        Cooking,
        Loading
    };

    enum class AssetViewerReloadAction : uint8_t
    {
        None,
        StartCook
    };

    struct AssetViewerReloadState
    {
        uint32_t DisplayedVersion = 0;
        uint32_t CandidateVersion = 0;
        uint32_t AttemptCount = 0;
        AssetViewerReloadPhase Phase = AssetViewerReloadPhase::Idle;
        bool bChangePending = false;
    };

    /// 待機中なら焼き直しを要求し、処理中なら何度変更があっても保留は 1 件にまとめる。
    AssetViewerReloadAction NotifyAssetViewerSourceChanged(AssetViewerReloadState& state);

    /// 待機中なら焼き直しを開始して候補の版を返す。処理中なら状態を変えずに 0 を返す。
    uint32_t BeginAssetViewerCook(AssetViewerReloadState& state);

    /// 焼き直しに成功したら読み込みに進む。失敗したら保留中の変更がある場合だけ再開を求める。
    AssetViewerReloadAction FinishAssetViewerCook(AssetViewerReloadState& state, bool bSucceeded);

    /// 読み込みに成功したときだけ表示版を更新し、成否にかかわらず保留中の変更があれば焼き直しを求める。
    AssetViewerReloadAction FinishAssetViewerLoad(AssetViewerReloadState& state, bool bSucceeded);

    /// 資産名と版から viewer/<名前>#<版> 形式の論理パスを作る。
    NorvesLib::Core::Container::String MakeAssetViewerVersionedPath(
        NorvesLib::Core::Container::StringView name, uint32_t version);

    /// 添字と拡張子を除いたファイル名から、ASCII の英数字と -、_ だけを使った 48 文字以内の資産名を作る。
    NorvesLib::Core::Container::String MakeAssetViewerAssetName(
        size_t index, NorvesLib::Core::Container::StringView logicalPath);

    struct AssetViewerPlaybackState
    {
        bool bHasClip = false;
        size_t ClipIndex = 0;
        NorvesLib::Core::Container::String ClipName;
        float TimeSeconds = 0.0f;
        bool bPlaying = false;
        bool bLooping = true;
        float PlaybackRate = 1.0f;
    };

    struct AssetViewerCarryState
    {
        bool bHasCamera = false;
        NorvesLib::Math::Vector3 CameraPosition;
        float CameraYaw = 0.0f;
        float CameraPitch = 0.0f;
        float TurntableAngleDegrees = 0.0f;
        float TurntableDegreesPerSecond = 0.0f;
        bool bTurntablePaused = false;
        AssetViewerPlaybackState Playback;
    };

    /// 元の添字に同名のクリップがなければ先頭から同名のものを探す。見つかったときだけ outIndex に書く。
    bool ResolveAssetViewerCarriedClip(
        const AssetViewerPlaybackState& state,
        NorvesLib::Core::Container::Span<const NorvesLib::Core::Container::String> newClipNames,
        size_t& outIndex);

    /// 新しいクリップの長さに合わせ、ループ時は終点で先頭に戻し、それ以外は始点と終点の間に収める。
    float ClampAssetViewerCarriedTime(float timeSeconds, float durationSeconds, bool bLooping);

    /// 末尾の maxBytes バイトから、先頭の行の断片と末尾の空行を除き、最後の maxLines 行を古い順に返す。
    void ExtractAssetViewerOutputTail(
        NorvesLib::Core::Container::Span<const uint8_t> bytes, size_t maxLines, size_t maxBytes,
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& outLines);
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

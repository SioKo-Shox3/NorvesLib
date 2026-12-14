// カットシーンの編集画面とサブルーチンが共有する状態と操作の依頼をまとめる。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "Cinematic/TimelineEditModel.h"
#include "Cinematic/TimelineJson.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace Game::Cutscene
{
    /// トラックごとの表示と編集の設定。タイムラインと同じ順で並べ、ファイルには保存しない。
    struct CutsceneEditorTrackFlags
    {
        bool bEnabled = true;
        bool bLocked = false;
        bool bSolo = false;
    };

    /// サブルーチンが更新し、編集画面に表示するプレイヤーの準備状況。
    enum class CutsceneEditorPlayerStatus : uint8_t
    {
        NotLoaded,
        Preparing,
        Ready,
        Failed
    };

    /// 編集画面の OnImGui とサブルーチンの Tick が共有する状態。GameThread 専用。
    struct CutsceneEditorState
    {
        // 文書
        NorvesLib::Modules::Cinematic::TimelineEditModel Model;
        NorvesLib::Core::Container::String FilePath;     // 起動引数で指定した表示用のパス
        NorvesLib::Core::Container::String ResolvedPath; // 読み込みに成功したときに決まる保存先の実パス(UTF-8)
        bool bDocumentLoaded = false;
        NorvesLib::Modules::Cinematic::TimelineDiagnostics LoadDiagnostics; // 読み込みや再読込に失敗した理由
        NorvesLib::Modules::Cinematic::TimelineDiagnostics LintDiagnostics; // 現在の版の診断
        bool bExternalChangePending = false; // 未保存の編集があるため外部の変更を取り込んでいない
        NorvesLib::Core::Container::String StatusMessage; // 直近の操作の結果

        // 再生ヘッド
        NorvesLib::Modules::Cinematic::TimelineTick Playhead = 0;
        bool bPlaying = false;
        bool bLoop = false;
        NorvesLib::Modules::Cinematic::TimelineTick LoopStart = 0;
        NorvesLib::Modules::Cinematic::TimelineTick LoopEnd = 0;

        // トラック
        NorvesLib::Core::Container::VariableArray<CutsceneEditorTrackFlags> TrackFlags;
        uint32_t TrackFlagsSerial = 0; // 有効かソロを切り替えたら 1 増やし、プレビューの再構築を知らせる
        int32_t SelectedTrack = -1;

        // true なら演出のカメラ、false なら自由なカメラで見る。
        bool bLookThroughCamera = true;

        // 編集画面が依頼を立て、サブルーチンの Tick が処理してから false に戻す。
        bool bRequestSave = false;
        bool bRequestReloadDiscard = false; // 未保存の編集を捨ててファイルから読み直す
        bool bRequestClose = false;

        // サブルーチンから編集画面へ
        CutsceneEditorPlayerStatus PlayerStatus = CutsceneEditorPlayerStatus::NotLoaded;

        // OnImGui の先頭で毎フレーム更新する。
        bool bImGuiWantsMouse = false;
        bool bImGuiWantsKeyboard = false;
        // 確定も取り消しもしていない編集があるか。OnImGui の先頭で false に戻し、
        // インスペクタで値・ハンドル・クリップの範囲をドラッグまたは直接入力している間と、
        // タイムラインでキーを押してから離すまでの間は、各パネルが true にする。
        bool bEditInProgress = false;
    };

    /// 文書内のトラック番号でプレビューに含めるかを判定する。設定がまだないトラックには既定値を使う。
    [[nodiscard]] inline bool IsCutsceneEditorTrackPreviewed(const CutsceneEditorState& state, size_t index)
    {
        const auto& flags = state.TrackFlags;
        const auto flag = index < flags.size() ? flags[index] : CutsceneEditorTrackFlags{};
        return flag.bEnabled && (flag.bSolo || std::none_of(flags.begin(), flags.end(),
                                                            [](const auto& other) { return other.bSolo; }));
    }
} // namespace Game::Cutscene

#endif

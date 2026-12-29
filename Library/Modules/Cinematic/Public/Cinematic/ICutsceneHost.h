// カットシーンのプレイヤーがゲーム側に依頼する操作と、借りたアクターの復元範囲を定める。
#pragma once

#include "Cinematic/TimelineEvaluator.h"
#include "Delegate/Delegate.h"
#include "Math/Quaternion.h"
#include "Math/Vector3.h"

namespace NorvesLib::Modules::Cinematic
{
    /// ホストが採番する借用ハンドル。0 は無効。
    struct CutsceneActorHandle
    {
        uint64_t Value = 0;

        /// ホストが割り当てた番号を持つかを返す。
        [[nodiscard]] bool IsValid() const { return Value != 0; }
        /// ホストが割り当てた番号を比較する。
        bool operator==(const CutsceneActorHandle&) const = default;
    };

    /// アクターの物理ボディの種別。None はボディを持たないことを表す。
    enum class CutsceneBodyType : uint8_t { None, Static, Dynamic, Kinematic };
    enum class CutsceneAssetLoadState : uint8_t { Ready, Loading, Failed };
    enum class CutsceneEndReason : uint8_t { Finished, Skipped, Aborted };

    enum class CutsceneRestoreMask : uint8_t
    {
        None = 0,
        Transform = 1 << 0,
        Visibility = 1 << 1,
        AnimationTime = 1 << 2,
        AnimationPlayback = 1 << 3,
        Body = 1 << 4,
        Components = 1 << 5,
        All = 0x3F
    };

    [[nodiscard]] constexpr CutsceneRestoreMask operator|(CutsceneRestoreMask lhs, CutsceneRestoreMask rhs)
    {
        return static_cast<CutsceneRestoreMask>(static_cast<uint8_t>(lhs) | static_cast<uint8_t>(rhs));
    }

    [[nodiscard]] constexpr CutsceneRestoreMask operator&(CutsceneRestoreMask lhs, CutsceneRestoreMask rhs)
    {
        return static_cast<CutsceneRestoreMask>(static_cast<uint8_t>(lhs) & static_cast<uint8_t>(rhs));
    }

    [[nodiscard]] constexpr CutsceneRestoreMask operator~(CutsceneRestoreMask mask)
    {
        return static_cast<CutsceneRestoreMask>(~static_cast<uint8_t>(mask) & static_cast<uint8_t>(CutsceneRestoreMask::All));
    }

    [[nodiscard]] constexpr bool HasAnyRestoreBits(CutsceneRestoreMask mask, CutsceneRestoreMask bits)
    {
        return (mask & bits) != CutsceneRestoreMask::None;
    }

    /// 借りる前のアクターの状態。保存と復元はホストが受け持つ。
    struct CutsceneActorState
    {
        bool bHasTransform = false;
        Math::Vector3 LocalPosition{0, 0, 0};
        Math::Quaternion LocalRotation;
        Math::Vector3 LocalScale{1, 1, 1};

        bool bHasVisibility = false;
        bool bVisible = true;

        bool bHasAnimation = false;
        float AnimationTimeSeconds = 0.0f;
        bool bAnimationPlaying = false;
        float AnimationPlaybackRate = 1.0f;
        bool bAnimationLooping = false;

        CutsceneBodyType BodyType = CutsceneBodyType::None;
        /// ホストが決めたコンポーネント順に、1 は有効、0 は無効を表す。
        Container::VariableArray<uint8_t> ComponentEnabled;
    };

    struct CutsceneDispatchContext
    {
        TimelineTick Tick = 0;
        bool bSkipping = false;
    };

    /// スキップ中に同じキーへ書いた直近の仮の値を返す。まだ書いていなければ false を返す。
    using CutsceneStateLookup = Core::Delegate<bool, const Container::String&, Container::String&>;

    /// 再生中の選択などから分岐の値を決める、任意のインターフェース。
    class ICutsceneBranchResolver
    {
    public:
        /// 分岐の解決に使った資源を解放する。
        virtual ~ICutsceneBranchResolver() = default;

        /// true なら outValue を分岐の値に使う。false ならスキップ中の一時的な値を優先し、なければホストの状態を読む。
        [[nodiscard]] virtual bool TryResolveBranch(const TimelineControlOp& op, Container::String& outValue) = 0;
    };

    /// GameThread 専用。ホストはプレイヤーの寿命の間、生存していること。
    /// コールバックの中からプレイヤーの操作（Play・Skip・Abort など）を呼ばないこと。
    class ICutsceneHost
    {
    public:
        /// ホストが所有する資源を解放する。
        virtual ~ICutsceneHost() = default;

        /// 再生に必要な資源の読み込みを要求する。
        virtual void RequestAssets(const TimelineRequires& requirements) = 0;
        /// 再生準備中に先頭の動画クリップを 1 回だけ渡す。
        virtual void PrepareVideo(const TimelineVideoClip& clip) { (void)clip; }
        /// 要求した資源の読み込み状態を返す。
        [[nodiscard]] virtual CutsceneAssetLoadState GetAssetLoadState() const = 0;

        /// Host 由来は論理名から引き、Spawn 由来は actor.Asset から生成する。解決できなければ無効なハンドルを返す。
        [[nodiscard]] virtual CutsceneActorHandle ResolveActor(const TimelineActor& actor) = 0;
        /// アクターがホストの World に所属し、破棄を予約されていなければ true を返す。
        [[nodiscard]] virtual bool IsActorAlive(CutsceneActorHandle actor) const = 0;
        /// アクターの親子階層での深さを返す。親がなければ 0 を返す。
        /// 浅いアクターから先に書くため、子のワールド座標は親の最終姿勢を基準に決まる。
        [[nodiscard]] virtual uint32_t GetActorDepth(CutsceneActorHandle actor) const { (void)actor; return 0; }
        /// アクターを借りる直前の状態を outState に保存できれば true を返す。
        virtual bool CaptureActorState(CutsceneActorHandle actor, CutsceneActorState& outState) = 0;
        /// 物理ボディを持つアクターのボディ種別を切り替える。
        virtual void SetActorBodyType(CutsceneActorHandle actor, CutsceneBodyType bodyType) = 0;
        /// 位置と回転を各々の座標系で適用し、可視状態とアニメーションのクリップ列を反映する。
        virtual void ApplyActorFrame(CutsceneActorHandle actor, const EvaluatedActor& frame) = 0;
        /// 書き込みごとに、全アクターの ApplyActorFrame を呼び終えた後、ApplyEnv の前に 1 回呼ぶ。
        /// 書き込むアクターがいないときも呼ぶ。
        virtual void OnActorFramesWritten() {}
        /// 保存状態のうち mask に含まれる項目だけを戻す。
        virtual void RestoreActorState(CutsceneActorHandle actor, const CutsceneActorState& state, CutsceneRestoreMask mask) = 0;
        /// アクターを非表示にする。
        virtual void HideActor(CutsceneActorHandle actor) = 0;
        /// アクターの破棄を要求する。
        virtual void DestroyActor(CutsceneActorHandle actor) = 0;

        /// 再生準備中の暗転の基準にする現在のカメラを返す。
        [[nodiscard]] virtual Core::Rendering::CameraProxy GetCurrentCamera() const = 0;
        /// CameraDirector にショットと開始時のブレンドを渡し、ハンドルを返す。
        virtual ShotHandle PushShot(const CameraShotState& state, const BlendSpec& blendIn) = 0;
        /// CameraDirector の指定ショットを更新できれば true を返す。
        virtual bool UpdateShot(ShotHandle handle, const CameraShotState& state) = 0;
        /// CameraDirector に終了時のブレンドを渡し、指定ショットを解放できれば true を返す。
        virtual bool ReleaseShot(ShotHandle handle, const BlendSpec& blendOut) = 0;
        /// CameraDirector にカメラのカットを通知する。
        virtual void Cut() = 0;
        /// 注視・フォーカス対象のワールド位置を使ってショットを補う。
        virtual void ResolveCameraActors(const EvaluatedCamera& camera, CutsceneActorHandle lookAtActor,
                                         CutsceneActorHandle focusActor, CameraShotState& inOutState)
        {
            (void)camera;
            (void)lookAtActor;
            (void)focusActor;
            (void)inOutState;
        }

        /// イベントを発生時刻とスキップ状態とともにゲーム側へ送る。
        virtual void DispatchEvent(const TimelineEvent& event, const CutsceneDispatchContext& context) = 0;
        /// 評価した環境設定をシーンに反映する。
        virtual void ApplyEnv(const EvaluatedEnv& env)
        {
            (void)env;
        }
        /// 評価した露出やプロファイルをポスト処理に反映する。
        virtual void ApplyPost(const Timeline& timeline, const EvaluatedPost& post)
        {
            (void)timeline;
            (void)post;
        }
        /// 評価時点で有効な字幕を表示に反映する。
        virtual void ApplySubtitles(const Timeline& timeline, const Container::VariableArray<EvaluatedSubtitle>& subtitles)
        {
            (void)timeline;
            (void)subtitles;
        }
        /// 字幕の反映後に毎回呼ぶ。bActive が偽なら表示する動画はない。
        virtual void ApplyVideo(const Timeline& timeline, const EvaluatedVideo& video)
        {
            (void)timeline;
            (void)video;
        }
        /// 指定時刻の音声キューを処理する。
        virtual void PlayAudioCue(const TimelineAudioCue& cue, const CutsceneDispatchContext& context)
        {
            (void)cue;
            (void)context;
        }
        /// タイムラインで指定された生成・退場の操作をアクターに反映する。
        virtual void ApplyLifecycle(CutsceneActorHandle actor, TimelineLifecycleAction action, const CutsceneDispatchContext& context)
        {
            (void)actor;
            (void)action;
            (void)context;
        }
        /// プレイヤーの状態が変わったときに、一時停止（true）または再開（false）を通知する。
        /// 演出が所有する再生中の音などの停止・再開に使う。終了（Finished・Skipped・Aborted）は OnCutsceneEnded で通知する。
        virtual void OnPlaybackPauseChanged(bool bPaused) { (void)bPaused; }
        /// 別のモードが重なったとき（true）と戻ったとき（false）に通知する。
        /// OnPlaybackPauseChanged とは別に、モードが重なっている間だけ動画を隠すために使う。
        virtual void OnModeSuspendChanged(bool bSuspended) { (void)bSuspended; }
        /// カットシーンの終了理由をゲーム側へ通知する。
        virtual void OnCutsceneEnded(CutsceneEndReason reason)
        {
            (void)reason;
        }

        /// ゲームの GameStateStore から分岐に使う状態キーを読み、値が得られれば true を返す。
        [[nodiscard]] virtual bool TryReadStateKey(const Container::String& key, Container::String& outValue) const = 0;

        /// state.set などのイベントを送った後に TryReadStateKey で読める値を、状態を変えずに求める。
        /// 現在値は readOverride で取得し、仮の値がないときだけゲームの状態を使う。readOverride は呼び出し中だけ有効。
        /// 求められたら outKey と outValue に書いて true を返す。後続のイベントと分岐がこの値を使う。
        [[nodiscard]] virtual bool TryPreviewStateEvent(const TimelineEvent& event, const CutsceneStateLookup& readOverride,
                                                       Container::String& outKey, Container::String& outValue) const
        {
            (void)event;
            (void)readOverride;
            (void)outKey;
            (void)outValue;
            return false;
        }
    };

    /// 再生完了またはスキップでアクターを返すときに、保存状態から戻す項目を返す。
    [[nodiscard]] CutsceneRestoreMask GetCutsceneRestoreMask(TimelineActorOnEnd onEnd);
} // namespace NorvesLib::Modules::Cinematic

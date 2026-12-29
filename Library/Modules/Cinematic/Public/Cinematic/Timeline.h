// カットシーンの時刻、キーチャンネル、各トラックとタイムラインの構造を定める。
#pragma once

#include "Cinematic/CinematicTypes.h"
#include "Cinematic/HandheldNoise.h"
#include "Math/Vector3.h"
#include "Math/Quaternion.h"
#include "Container/Containers.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace Container = Core::Container;

    using TimelineTick = int64_t;
    /// 1 tick は 1/48000 秒。24・30・60 fps の各フレームと 48 kHz 音声の各標本を整数で表せる。
    inline constexpr int64_t TimelineTicksPerSecond = 48000;
    inline constexpr int64_t TimelineFormatVersion = 1;

    /// JSON の数は double で読むため、絶対値が 2^53 を超える tick は正確な往復を保証できない。
    inline constexpr TimelineTick TimelineMaxAbsTick = TimelineTick{1} << 53;

    /// 読み込み・検査・書き出しで共通の tick 範囲を使う。両端を含む。
    [[nodiscard]] constexpr bool IsTimelineTickInRange(TimelineTick tick)
    {
        return -TimelineMaxAbsTick <= tick && tick <= TimelineMaxAbsTick;
    }

    [[nodiscard]] constexpr double TimelineTicksToSeconds(TimelineTick tick)
    {
        return static_cast<double>(tick) / TimelineTicksPerSecond;
    }

    /// 最も近い整数 tick に丸める。ちょうど半分はゼロから遠い側、非有限の秒数は 0、
    /// 有限の秒数が表現範囲を超える場合は TimelineTick の上限または下限とする。
    [[nodiscard]] TimelineTick TimelineSecondsToTicks(double seconds);

    enum class TimelineInterp : uint8_t { Step, Linear, Bezier, CatmullRom, Ease };
    enum class TimelineEase : uint8_t
    {
        Linear, InQuad, OutQuad, InOutQuad, InCubic, OutCubic, InOutCubic, InSine, OutSine, InOutSine, SmoothStep
    };

    /// 区間の始点を (0,0)、終点を (1,1) に正規化した CSS cubic-bezier の制御点。
    /// X は区間内の時間の割合 [0,1]。Y は値の進み具合で、行き過ぎを表すために範囲外も許す。
    struct TimelineBezierHandle
    {
        float X = 0.0f;
        float Y = 0.0f;
    };

    /// 既定の制御点の組は直線と同じ進みになる。
    inline constexpr TimelineBezierHandle TimelineDefaultTangentOut{1.0f / 3.0f, 1.0f / 3.0f};
    inline constexpr TimelineBezierHandle TimelineDefaultTangentIn{2.0f / 3.0f, 2.0f / 3.0f};

    /// キー i の Interp が i から i+1 への補間を決める。Ease は Interp が Ease のときだけ使う。
    /// Bezier の P1 は Keys[i].TangentOut、P2 は Keys[i+1].TangentIn。
    template <typename T>
    struct TimelineKey
    {
        TimelineTick Tick = 0;
        T Value{};
        TimelineInterp Interp = TimelineInterp::Linear;
        TimelineEase Ease = TimelineEase::InOutCubic;
        TimelineBezierHandle TangentIn = TimelineDefaultTangentIn;
        TimelineBezierHandle TangentOut = TimelineDefaultTangentOut;
    };

    /// キーの時刻は厳密に増加する。空なら対象を動かさず、区間外では端のキーの値を保つ。
    /// bool は常に Step、四元数の回転補間には最短経路の Slerp を使う。
    template <typename T>
    struct TimelineChannel
    {
        Container::VariableArray<TimelineKey<T>> Keys;

        [[nodiscard]] bool IsEmpty() const { return Keys.empty(); }
    };

    using TimelineFloatChannel = TimelineChannel<float>;
    using TimelineVector3Channel = TimelineChannel<Math::Vector3>;
    using TimelineQuaternionChannel = TimelineChannel<Math::Quaternion>;
    using TimelineBoolChannel = TimelineChannel<bool>;

    /// VideoClip はタイムラインに 1 本だけ置ける全画面の動画トラック。
    enum class TimelineTrackKind : uint8_t
    {
        Camera, Transform, Visibility, Animation, Env, Post, Audio, Subtitle, Event, Control, Lifecycle, VideoClip
    };

    enum class TimelineActorSource : uint8_t { Host, Spawn };
    enum class TimelineActorOnEnd : uint8_t { Keep, Restore, Hide, Destroy };

    struct TimelineActor
    {
        Container::String Name;  // 呼び出し側が解決する論理名。
        TimelineActorSource Source = TimelineActorSource::Host;
        Container::String Asset; // Spawn で使うモデルの論理 ID。
        TimelineActorOnEnd OnEnd = TimelineActorOnEnd::Restore;
    };

    /// アセットは Models/Character/character のような論理 ID で指定する。
    /// 絶対パス、ドライブ名、逆斜線（\）、親ディレクトリ（..）を含むパスの直書きは禁止。
    struct TimelineRequires
    {
        Container::VariableArray<Container::String> Models;
        Container::VariableArray<Container::String> Clips;
        Container::VariableArray<Container::String> Audio;
        Container::VariableArray<Container::String> Videos;
    };

    enum class TimelineShotBlendMode : uint8_t { Cut, Blend };

    struct TimelineShotBlend
    {
        TimelineShotBlendMode Mode = TimelineShotBlendMode::Cut;
        TimelineTick Duration = 0;
        BlendCurve Curve = BlendCurve::EaseInOut;
    };

    struct TimelineShotLookAt
    {
        bool bEnabled = false;
        Container::String Actor;
        Math::Vector3 Offset{0, 0, 0}; // アクターのローカル座標。
    };

    enum class TimelineFocusMode : uint8_t { None, Actor, Point, Keys };

    /// Actor では Actor と Offset、Point では Point、Keys では Distance（m）を使う。
    struct TimelineShotFocus
    {
        TimelineFocusMode Mode = TimelineFocusMode::None;
        Container::String Actor;
        Math::Vector3 Offset{0, 0, 0};
        Math::Vector3 Point{0, 0, 0};
        TimelineFloatChannel Distance;
    };

    /// キーの時刻はタイムラインの絶対 tick。Start ≤ tick ≤ End で有効。
    /// 重なったショットは Start が大きいもの、同じなら Shots の添字が大きいものを選ぶ。
    struct TimelineCameraShot
    {
        TimelineTick Start = 0;
        TimelineTick End = 0;
        TimelineShotBlend BlendIn;
        TimelineVector3Channel Position;
        TimelineQuaternionChannel Rotation;
        TimelineShotLookAt LookAt;
        TimelineFloatChannel FocalLengthMm;
        TimelineFloatChannel Aperture;
        TimelineFloatChannel ExposureEV100;
        TimelineShotFocus Focus;
        bool bHasHandheld = false;
        HandheldSettings Handheld; // Seed が 0 のときは評価器がタイムラインの Seed から決める。
        TimelineFloatChannel Letterbox; // 適用量（0〜1）。
        float LetterboxAspect = 2.39f;
        TimelineFloatChannel Fade; // 適用量（0〜1）。
        float FadeColor[3] = {0.0f, 0.0f, 0.0f};
    };

    struct TimelineCameraTrack
    {
        Container::VariableArray<TimelineCameraShot> Shots;
    };

    enum class TimelineSpace : uint8_t { World, Parent };

    struct TimelineTransformTrack
    {
        Container::String Actor;
        TimelineSpace Space = TimelineSpace::World;
        TimelineVector3Channel Position;
        TimelineQuaternionChannel Rotation;
    };

    struct TimelineVisibilityTrack
    {
        Container::String Actor;
        TimelineBoolChannel Keys;
    };

    /// タイムライン上の配置は [Start, End]（tick）、クリップ内の時刻は秒。
    /// JSON の end は任意で、省くと DeriveTimelineAnimationClipEnd で導く。
    /// ClipEndSeconds が 0 の場合は終端を定めず、ループも終端への丸めも行わない。
    /// 重みは Start から BlendIn の間に直線で立ち上がり、End までの BlendOut の間に直線で下がる。
    struct TimelineAnimationClip
    {
        TimelineTick Start = 0;
        TimelineTick End = 0;
        Container::String Clip;
        float ClipStartSeconds = 0.0f;
        float ClipEndSeconds = 0.0f;
        float Rate = 1.0f;
        TimelineTick BlendIn = 0;
        TimelineTick BlendOut = 0;
        bool bLoop = false;
    };

    /// 非ループで開始秒・終了秒・速度が有限、終了秒が開始秒より後、速度が正なら、
    /// 秒数の差を速度で割って TimelineSecondsToTicks で丸め、Start に足す。和の上限は INT64_MAX。
    /// 上の条件を満たさなければ Start と timelineDuration の大きい方を使う。
    /// 非ループで開始 tick と開始秒が 0、終了秒と速度が 1 なら終端は 48000。
    [[nodiscard]] TimelineTick DeriveTimelineAnimationClipEnd(const TimelineAnimationClip& clip, TimelineTick timelineDuration);

    struct TimelineAnimationTrack
    {
        Container::String Actor;
        Container::VariableArray<TimelineAnimationClip> Clips;
    };

    /// 空の LUT の作り直しは負荷が高いため、太陽の位置・時刻・雲量は
    /// カットや暗転の陰で段階的に（Step）変えるのを既定とする。
    struct TimelineEnvTrack
    {
        TimelineFloatChannel SunAltitudeDegrees;
        TimelineFloatChannel SunAzimuthDegrees;
        TimelineFloatChannel Fog; // 霧の濃さの倍率。
        /// 時刻（時、[0, 24)）。EnvironmentSystem の上書き層で TimeOfDayHours だけを書き換える。
        /// 太陽の位置や天候の予定表は動かさない。太陽の位置は SunAltitudeDegrees と SunAzimuthDegrees で別に指定する。
        TimelineFloatChannel TimeOfDayHours;
        TimelineFloatChannel RainIntensity; // 雨量（0〜1）。
        TimelineFloatChannel CloudCover; // 雲量（0〜1）。
    };

    struct TimelinePostTrack
    {
        TimelineFloatChannel ExposureCompensation;
        Container::String Profile; // ポスト設定の論理 ID。空なら変更しない。
    };

    /// スキップ時も Run の状態変更は順に一度ずつ実行し、Drop の見た目や音は捨てる。
    enum class TimelineOnSkip : uint8_t { Run, Drop };

    struct TimelineAudioCue
    {
        TimelineTick Tick = 0;
        Container::String Clip;
        float Volume = 1.0f;
        TimelineOnSkip OnSkip = TimelineOnSkip::Drop;
    };

    struct TimelineAudioTrack
    {
        Container::VariableArray<TimelineAudioCue> Cues;
    };

    /// TextId は文字列表のキー。GR69 までは形式と検査のみを扱い、画面表示は行わない。
    struct TimelineSubtitleCue
    {
        TimelineTick Tick = 0;
        TimelineTick Duration = 0;
        Container::String TextId;
    };

    struct TimelineSubtitleTrack
    {
        Container::VariableArray<TimelineSubtitleCue> Cues;
    };

    enum class TimelineEventArgType : uint8_t { String, Number, Bool };

    struct TimelineEventArg
    {
        Container::String Key;
        TimelineEventArgType Type = TimelineEventArgType::String;
        Container::String StringValue;
        double NumberValue = 0.0;
        bool bBoolValue = false;
    };

    /// 状態を変える event の標準の形。GameStateStore の key へ value（bool か数）を書く。Skip でも 1 回だけ適用するため onSkip は run にする。
    inline constexpr const char* TimelineStateSetEventName = "state.set";
    inline constexpr const char* TimelineStateSetKeyArg = "key";
    inline constexpr const char* TimelineStateSetValueArg = "value";

    struct TimelineEvent
    {
        TimelineTick Tick = 0;
        Container::String Name;
        Container::VariableArray<TimelineEventArg> Args;
        TimelineOnSkip OnSkip = TimelineOnSkip::Drop; // JSON の onSkip は必須。
    };

    struct TimelineEventTrack
    {
        Container::VariableArray<TimelineEvent> Events;
    };

    enum class TimelineControlOpKind : uint8_t { Branch, Jump };

    struct TimelineBranchTarget
    {
        Container::String Value;
        Container::String Label;
    };

    /// Branch は状態キー Key の値を Targets と照合してラベルへ飛ぶ。
    /// 一致しなければ DefaultLabel へ飛び、空ならそのまま進む。Jump は Label へ飛ぶ。
    /// 全 control トラックの op を tick、トラックの並び、トラック内の op の並びの順に実行する。
    /// ラベルへ飛んだら、その tick 以上の最初の op から再開する。同じ tick の op も実行する。
    struct TimelineControlOp
    {
        TimelineTick Tick = 0;
        TimelineControlOpKind Op = TimelineControlOpKind::Jump;
        Container::String Key;
        Container::VariableArray<TimelineBranchTarget> Targets;
        Container::String DefaultLabel;
        Container::String Label;
    };

    struct TimelineLabel
    {
        Container::String Name;
        TimelineTick Tick = 0;
    };

    struct TimelineControlTrack
    {
        Container::VariableArray<TimelineControlOp> Ops;
        /// このトラックに置くラベル。名前はルートの labels と全 control トラックの labels を合わせて一意。
        Container::VariableArray<TimelineLabel> Labels;
    };

    enum class TimelineLifecycleAction : uint8_t { Spawn, Despawn };

    struct TimelineLifecycleKey
    {
        TimelineTick Tick = 0;
        TimelineLifecycleAction Action = TimelineLifecycleAction::Spawn;
        Container::String Actor;
    };

    struct TimelineLifecycleTrack
    {
        Container::VariableArray<TimelineLifecycleKey> Keys;
    };

    /// [Start, End) で動画を全画面に流す。フェードは不透明度を直線で上げ下げする。
    struct TimelineVideoClip
    {
        TimelineTick Start = 0;
        TimelineTick End = 0;
        Container::String Video; // 動画の論理 ID。
        float Volume = 1.0f;     // 0 なら音を出さない。
        TimelineTick FadeIn = 0;
        TimelineTick FadeOut = 0;
    };

    struct TimelineVideoTrack
    {
        Container::VariableArray<TimelineVideoClip> Clips;
    };

    /// Kind に対応する欄だけを使う。Name は tick と組にして乱数の種をハッシュするほか、
    /// エディタに表示する。イベントの実行順は時刻、トラックの並び順、キーの並び順で決まる。
    struct TimelineTrack
    {
        TimelineTrackKind Kind = TimelineTrackKind::Event;
        Container::String Name;
        TimelineCameraTrack Camera;
        TimelineTransformTrack Transform;
        TimelineVisibilityTrack Visibility;
        TimelineAnimationTrack Animation;
        TimelineEnvTrack Env;
        TimelinePostTrack Post;
        TimelineAudioTrack Audio;
        TimelineSubtitleTrack Subtitle;
        TimelineEventTrack Event;
        TimelineControlTrack Control;
        TimelineLifecycleTrack Lifecycle;
        TimelineVideoTrack Video;
    };

    struct Timeline
    {
        Container::String Id;
        uint32_t FrameRate = 30; // 48000 を割り切る正の整数。
        TimelineTick Duration = 0;
        uint32_t Seed = 0;
        TimelineRequires Requires;
        Container::VariableArray<TimelineActor> Actors;
        Container::VariableArray<TimelineTrack> Tracks;
        Container::VariableArray<TimelineLabel> Labels;

        /// 論理名に一致するアクターの添字。見つからなければ -1。
        [[nodiscard]] int32_t FindActorIndex(const Container::String& name) const;
        /// ルートの labels だけを探し、名前に一致するラベルの添字を返す。見つからなければ -1。
        [[nodiscard]] int32_t FindLabelIndex(const Container::String& name) const;
        /// ルート、続いて Tracks の並び順に各 control の labels を探し、最初に一致した tick を outTick に返す。
        /// 見つからなければ outTick を変更せず false を返す。
        [[nodiscard]] bool TryFindLabelTick(const Container::String& name, TimelineTick& outTick) const;
    };
}

// 指定した tick の状態と、区間内にある離散イベントを取り出す。
#pragma once

#include "Cinematic/CameraDirector.h"
#include "Cinematic/Timeline.h"

namespace NorvesLib::Modules::Cinematic
{
    [[nodiscard]] constexpr uint64_t SplitMix64(uint64_t x)
    {
        x += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    }

    /// トラック名の各コード単位を下位バイトから順に FNV-1a に渡す。
    [[nodiscard]] inline uint64_t HashTimelineTrackTick(const Container::String& trackName, TimelineTick tick)
    {
        uint64_t hash = 14695981039346656037ULL;
        for (const auto ch : trackName)
        {
            uint64_t unit = static_cast<uint64_t>(ch);
            for (size_t i = 0; i < sizeof(ch); ++i)
            {
                hash = (hash ^ (unit & 0xffULL)) * 1099511628211ULL;
                unit >>= 8;
            }
        }
        return SplitMix64(hash ^ static_cast<uint64_t>(tick));
    }

    /// 状態を持たず、同じ種・トラック名・tick からは常に同じ値を返す。
    [[nodiscard]] inline uint64_t TimelineRandom(uint32_t seed, const Container::String& trackName, TimelineTick tick)
    {
        return SplitMix64(static_cast<uint64_t>(seed) ^ HashTimelineTrackTick(trackName, tick));
    }

    [[nodiscard]] inline double TimelineRandomUnit(uint32_t seed, const Container::String& trackName, TimelineTick tick)
    {
        return static_cast<double>(TimelineRandom(seed, trackName, tick) >> 11) * 0x1.0p-53;
    }

    struct EvaluatedCamera
    {
        bool bActive = false;
        int32_t TrackIndex = -1;
        int32_t ShotIndex = -1;
        /// bBlendPending が true のとき、Shot.Camera は先のショットの合成前のカメラ。
        CameraShotState Shot;
        /// 重みが 1 未満で元ショットが -1 のとき、Director がゲームカメラからブレンドする。
        int32_t BlendFromShotIndex = -1;
        float BlendWeight = 1.0f;
        int32_t LookAtActorIndex = -1;
        /// 注視対象のワールド位置をタイムラインから得られず、呼び出し側で向きを決める。
        bool bLookAtPending = false;
        /// 呼び出し側がフォーカスの ObjectId を解決するアクターの番号。
        /// Shot.Focus・Shot.bDriveFocus・FocusActorIndex は常に同じショットから採る。
        int32_t FocusActorIndex = -1;
        /// 注視対象のローカルオフセット。bLookAtPending が true なら、呼び出し側が
        /// 対象のワールド回転をこのオフセットに掛け、対象のワールド位置に足して注視点を求める。
        Math::Vector3 LookAtOffset{0, 0, 0};
        /// 両ショットの注視をホストで解決してから、書き手が BlendWeight でカメラを合成する。
        bool bBlendPending = false;
        /// 元のショットの合成前のカメラ。評価器で確定できた向きも含む。
        Core::Rendering::CameraProxy BlendFromCamera;
        /// 元のショットの注視対象の番号とローカルオフセット。
        int32_t BlendFromLookAtActorIndex = -1;
        Math::Vector3 BlendFromLookAtOffset{0, 0, 0};
        /// 元のショットの注視をホストで解決する。
        bool bBlendFromLookAtPending = false;
    };

    struct EvaluatedAnimationClip
    {
        int32_t TrackIndex = -1;
        int32_t ClipIndex = -1;
        float ClipTimeSeconds = 0.0f;
        float Weight = 0.0f;
        /// TimelineAnimationClip::Clip から写したクリップの論理名。
        Container::String Clip;
    };

    struct EvaluatedActor
    {
        bool bHasPosition = false;
        bool bHasRotation = false;
        /// 位置と回転は、それぞれを最後に書いたトラックの座標系を持つ。
        TimelineSpace PositionSpace = TimelineSpace::World;
        TimelineSpace RotationSpace = TimelineSpace::World;
        Math::Vector3 Position{0, 0, 0};
        Math::Quaternion Rotation;
        bool bHasVisibility = false;
        bool bVisible = true;
        /// このアクターのアニメーショントラックにクリップが一つでもあれば、評価時刻にかかわらず true。
        bool bHasAnimation = false;
        /// 全トラックから重みが正のクリップだけを集める。該当するクリップがなければ、
        /// 直前のクリップの終端の姿勢を保たず、空の配列を返す。
        /// 空の配列を受け取った側は、メッシュを借りる前の姿勢に戻す。
        Container::VariableArray<EvaluatedAnimationClip> Clips;
    };

    struct EvaluatedEnv
    {
        bool bHasSunAltitude = false;
        float SunAltitudeDegrees = 0.0f;
        bool bHasSunAzimuth = false;
        float SunAzimuthDegrees = 0.0f;
        bool bHasFog = false;
        float Fog = 1.0f;
        bool bHasTimeOfDay = false;
        float TimeOfDayHours = 12.0f;
        bool bHasRainIntensity = false;
        float RainIntensity = 0.0f;
        bool bHasCloudCover = false;
        float CloudCover = 0.0f;
    };

    struct EvaluatedPost
    {
        bool bHasExposureCompensation = false;
        float ExposureCompensation = 0.0f;
        int32_t ProfileTrackIndex = -1;
    };

    struct EvaluatedSubtitle
    {
        int32_t TrackIndex = -1;
        int32_t CueIndex = -1;
    };

    struct EvaluatedVideo
    {
        bool bActive = false;
        int32_t TrackIndex = -1;
        int32_t ClipIndex = -1;
        TimelineTick ClipTime = 0; // クリップの開始からの経過時間。
        float Opacity = 0.0f;
    };

    struct EvaluatedFrame
    {
        TimelineTick Tick = 0;
        EvaluatedCamera Camera;
        /// Timeline::Actors と同じ数、同じ並び。
        Container::VariableArray<EvaluatedActor> Actors;
        EvaluatedEnv Env;
        EvaluatedPost Post;
        Container::VariableArray<EvaluatedSubtitle> Subtitles;
        EvaluatedVideo Video;
    };

    struct TimelineEventRef
    {
        TimelineTick Tick = 0;
        uint32_t TrackIndex = 0;
        uint32_t ItemIndex = 0;
        TimelineTrackKind Kind = TimelineTrackKind::Event;
    };

    namespace TimelineEvaluator
    {
        /// 前回の出力と再生順によらず、指定 tick の全状態を書き直す。時刻は丸めず、
        /// チャンネルは端の値を保ち、アニメーションは EvaluatedActor::Clips の規則に従う。
        /// ショット・字幕・動画はそれぞれの区間外で無効になる。
        void Evaluate(const Timeline& timeline, TimelineTick tick, EvaluatedFrame& outFrame);

        /// [fromTick, toTick) のイベント・音声・制御・寿命の項目で出力を置き換える。
        /// 時刻、トラック番号、項目番号の順で返し、fromTick >= toTick のときは空にする。
        void CollectEvents(const Timeline& timeline, TimelineTick fromTick, TimelineTick toTick,
                           Container::VariableArray<TimelineEventRef>& outEvents);
    }
}

// タイムラインの絶対時刻からショットと各トラックの値を求める。
#include "Cinematic/TimelineEvaluator.h"

#include "Cinematic/CameraBlend.h"
#include "Cinematic/TimelineCurves.h"
#include "Component/CameraComponent.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        // end >= start の差を、符号付き tick の両端をまたぐ場合も正確に取る。
        uint64_t TickDistance(TimelineTick start, TimelineTick end)
        {
            return static_cast<uint64_t>(end) - static_cast<uint64_t>(start);
        }

        template <typename T>
        bool SampleIfKeyed(const TimelineChannel<T>& channel, TimelineTick tick, T& value, bool& hasValue)
        {
            if (!channel.IsEmpty())
            {
                value = SampleTimelineChannel(channel, tick, value);
                hasValue = true;
                return true;
            }
            return false;
        }

        float RampWeight(uint64_t elapsed, TimelineTick duration)
        {
            if (duration <= 0 || elapsed >= static_cast<uint64_t>(duration))
            {
                return 1.0f;
            }
            return static_cast<float>(static_cast<double>(elapsed) / static_cast<double>(duration));
        }

        float EvaluateClipTime(const TimelineAnimationClip& clip, uint64_t elapsed)
        {
            const double start = clip.ClipStartSeconds;
            const double end = clip.ClipEndSeconds;
            const double localSeconds = static_cast<double>(elapsed) / TimelineTicksPerSecond;
            const double offset = localSeconds * clip.Rate;
            if (end == 0.0 || end <= start)
            {
                return static_cast<float>(start + offset);
            }
            if (!clip.bLoop)
            {
                return static_cast<float>(std::min(start + offset, end));
            }

            const double length = end - start;
            double wrapped = std::fmod(offset, length);
            if (wrapped < 0.0)
            {
                wrapped += length;
            }
            // float への丸めでも半開区間の終端に到達させない。
            const float time = static_cast<float>(start + wrapped);
            return time < clip.ClipEndSeconds ? time : std::nextafter(clip.ClipEndSeconds, clip.ClipStartSeconds);
        }

        struct LastEndedClip
        {
            const TimelineAnimationClip* Clip = nullptr;
            int32_t TrackIndex = -1;
            int32_t ClipIndex = -1;
        };

        void EvaluateAnimation(const TimelineAnimationTrack& track, int32_t trackIndex, TimelineTick tick,
                               EvaluatedActor& actor, LastEndedClip& lastEnded)
        {
            for (size_t i = 0; i < track.Clips.size(); ++i)
            {
                const auto& clip = track.Clips[i];
                // 終了時刻が同じなら走査順で後のものを残す。終端で重みが 0 になる場合も候補に含める。
                if (clip.Start <= clip.End && clip.End <= tick && (!lastEnded.Clip || clip.End >= lastEnded.Clip->End))
                {
                    lastEnded = {&clip, trackIndex, static_cast<int32_t>(i)};
                }
                if (tick < clip.Start || tick > clip.End)
                {
                    continue;
                }
                const uint64_t elapsed = TickDistance(clip.Start, tick);
                const float weight = std::min(RampWeight(elapsed, clip.BlendIn),
                                              RampWeight(TickDistance(tick, clip.End), clip.BlendOut));
                if (weight > 0.0f)
                {
                    actor.Clips.push_back({trackIndex, static_cast<int32_t>(i), EvaluateClipTime(clip, elapsed), weight, clip.Clip});
                }
            }
        }

        void AimAt(const Math::Vector3& direction, Math::Vector3& forward, Math::Vector3& right, Math::Vector3& up)
        {
            const double length = std::hypot(double(direction.x), double(direction.y), double(direction.z));
            if (!(length > 0.0) || !std::isfinite(length))
            {
                return; // 注視点と視点が一致したときは回転キーの基底を保つ。
            }
            forward = {static_cast<float>(direction.x / length), static_cast<float>(direction.y / length),
                       static_cast<float>(direction.z / length)};
            // Forward は +Z。正面では Up × Forward が Right (+X) になる。
            auto side = Math::Vector3::Cross(Math::Vector3::Up, forward);
            constexpr float minSquared = Math::Constants::EPSILON * Math::Constants::EPSILON;
            if (side.LengthSquared() <= minSquared)
            {
                // 極では回転キーの右軸を視線の垂直面に投影し、ロールを保つ。
                side = Math::Vector3::Cross(Math::Vector3::Cross(forward, right), forward);
                if (side.LengthSquared() <= minSquared)
                {
                    side = Math::Vector3::Cross(Math::Vector3::Cross(forward, Math::Vector3::Right), forward);
                }
            }
            right = side.Normalized();
            up = Math::Vector3::Cross(forward, right);
        }

        void EvaluatePose(const Timeline& timeline, const TimelineCameraShot& shot, const EvaluatedFrame& frame,
                          EvaluatedCamera& result)
        {
            const auto position = SampleTimelineChannel(shot.Position, frame.Tick, Math::Vector3::Zero);
            const auto rotation = SampleTimelineChannel(shot.Rotation, frame.Tick, Math::Quaternion::Identity);
            auto forward = rotation * Math::Vector3::Forward;
            auto right = rotation * Math::Vector3::Right;
            auto up = rotation * Math::Vector3::Up;
            if (shot.LookAt.bEnabled)
            {
                const int32_t index = timeline.FindActorIndex(shot.LookAt.Actor);
                result.LookAtActorIndex = index;
                result.LookAtOffset = shot.LookAt.Offset;
                const auto* actor = index >= 0 ? &frame.Actors[index] : nullptr;
                const auto& offset = result.LookAtOffset;
                const bool bHasOffset = offset.x != 0.0f || offset.y != 0.0f || offset.z != 0.0f;
                // 回転キーが無いと実際のワールド回転は台本から分からないため、オフセットがあればホストで解決する。
                if (actor && actor->bHasPosition && actor->PositionSpace == TimelineSpace::World &&
                    (actor->bHasRotation ? actor->RotationSpace == TimelineSpace::World : !bHasOffset))
                {
                    const auto target = actor->bHasRotation ? actor->Position + actor->Rotation * offset : actor->Position;
                    AimAt(target - position, forward, right, up);
                }
                else
                {
                    result.bLookAtPending = true;
                }
            }

            auto& camera = result.Shot.Camera;
            camera.PositionX = position.x;
            camera.PositionY = position.y;
            camera.PositionZ = position.z;
            camera.ForwardX = forward.x;
            camera.ForwardY = forward.y;
            camera.ForwardZ = forward.z;
            camera.RightX = right.x;
            camera.RightY = right.y;
            camera.RightZ = right.z;
            camera.UpX = up.x;
            camera.UpY = up.y;
            camera.UpZ = up.z;
        }

        void EvaluateFocus(const Timeline& timeline, const TimelineShotFocus& focus, TimelineTick tick,
                           EvaluatedCamera& result)
        {
            auto& settings = result.Shot.Focus;
            switch (focus.Mode)
            {
            case TimelineFocusMode::None:
                return;
            case TimelineFocusMode::Actor:
                settings.Mode = FocusMode::TrackEntity;
                settings.TargetOffset = focus.Offset;
                result.FocusActorIndex = timeline.FindActorIndex(focus.Actor);
                break;
            case TimelineFocusMode::Point:
                settings.Mode = FocusMode::TrackPoint;
                settings.TargetPoint = focus.Point;
                break;
            case TimelineFocusMode::Keys:
                settings.Mode = FocusMode::Manual;
                settings.ManualDistance = SampleTimelineChannel(focus.Distance, tick, 0.0f);
                break;
            }
            result.Shot.bDriveFocus = true;
        }

        EvaluatedCamera EvaluateShot(const Timeline& timeline, const TimelineTrack& track,
                                     const TimelineCameraShot& shot, const EvaluatedFrame& frame)
        {
            EvaluatedCamera result{};
            EvaluatePose(timeline, shot, frame, result);
            EvaluateFocus(timeline, shot.Focus, frame.Tick, result);
            auto& camera = result.Shot.Camera;
            auto& lens = camera.Cinematic.Lens;
            lens.FocalLengthMm = SampleTimelineChannel(shot.FocalLengthMm, frame.Tick, lens.FocalLengthMm);
            const float aperture = SampleTimelineChannel(shot.Aperture, frame.Tick, camera.Aperture);
            if (!shot.ExposureEV100.IsEmpty())
            {
                const float ev = SampleTimelineChannel(shot.ExposureEV100, frame.Tick, camera.EV100);
                camera.Aperture = aperture;
                const float shutter = static_cast<float>(double(aperture) * aperture * 100.0 / (camera.ISO * std::exp2(double(ev))));
                if (!Core::Component::CameraComponent::TryBuildExposureSnapshot(camera.Aperture, shutter, camera.ISO,
                                                                               camera.ExposureCompensation, camera))
                {
                    camera.EV100 = ev;
                }
            }
            else if (!shot.Aperture.IsEmpty())
            {
                Core::Component::CameraComponent::TryBuildExposureSnapshot(aperture, camera.ShutterSpeed, camera.ISO,
                                                                           camera.ExposureCompensation, camera);
            }

            // 揺れは CameraDirector が自身の時刻で評価する。ここで渡すのは設定と決定済みの種だけ。
            if (shot.bHasHandheld)
            {
                auto& handheld = result.Shot.Handheld;
                handheld = shot.Handheld;
                if (handheld.Seed == 0)
                {
                    const auto seed = static_cast<uint32_t>(TimelineRandom(timeline.Seed, track.Name, shot.Start));
                    handheld.Seed = seed == 0 ? 1 : seed;
                }
            }
            auto& framing = camera.Cinematic.Framing;
            if (!shot.Letterbox.IsEmpty())
            {
                framing.LetterboxAmount = std::clamp(SampleTimelineChannel(shot.Letterbox, frame.Tick, 0.0f), 0.0f, 1.0f);
                framing.LetterboxAspect = shot.LetterboxAspect;
            }
            if (!shot.Fade.IsEmpty())
            {
                framing.FadeAmount = std::clamp(SampleTimelineChannel(shot.Fade, frame.Tick, 0.0f), 0.0f, 1.0f);
                std::copy_n(shot.FadeColor, 3, framing.FadeColor);
            }
            return result;
        }

        void EvaluateCamera(const Timeline& timeline, EvaluatedFrame& frame)
        {
            for (size_t i = 0; i < timeline.Tracks.size(); ++i)
            {
                const auto& track = timeline.Tracks[i];
                if (track.Kind != TimelineTrackKind::Camera)
                {
                    continue;
                }
                const auto& shots = track.Camera.Shots;
                int32_t active = -1;
                for (size_t j = 0; j < shots.size(); ++j)
                {
                    const auto& shot = shots[j];
                    if (shot.Start <= frame.Tick && frame.Tick <= shot.End &&
                        (active < 0 || shot.Start >= shots[active].Start))
                    {
                        active = static_cast<int32_t>(j);
                    }
                }
                if (active < 0)
                {
                    continue;
                }

                const auto& shot = shots[active];
                auto& result = frame.Camera;
                result = EvaluateShot(timeline, track, shot, frame);
                result.bActive = true;
                result.TrackIndex = static_cast<int32_t>(i);
                result.ShotIndex = active;
                const auto& blend = shot.BlendIn;
                const uint64_t elapsed = TickDistance(shot.Start, frame.Tick);
                if (blend.Mode != TimelineShotBlendMode::Blend || blend.Duration <= 0 ||
                    elapsed >= static_cast<uint64_t>(blend.Duration))
                {
                    return;
                }

                result.BlendWeight = EvaluateBlendCurve(blend.Curve, RampWeight(elapsed, blend.Duration));
                int32_t previous = -1;
                for (size_t j = 0; j < shots.size(); ++j)
                {
                    if (shots[j].Start < shot.Start && (previous < 0 || shots[j].Start >= shots[previous].Start))
                    {
                        previous = static_cast<int32_t>(j);
                    }
                }
                if (previous >= 0)
                {
                    const auto from = EvaluateShot(timeline, track, shots[previous], frame);
                    result.BlendFromShotIndex = previous;
                    if (from.bLookAtPending || result.bLookAtPending)
                    {
                        result.bBlendPending = true;
                        result.BlendFromCamera = from.Shot.Camera;
                        result.BlendFromLookAtActorIndex = from.LookAtActorIndex;
                        result.BlendFromLookAtOffset = from.LookAtOffset;
                        result.bBlendFromLookAtPending = from.bLookAtPending;
                    }
                    else
                    {
                        result.Shot.Camera = BlendCameraProxy(from.Shot.Camera, result.Shot.Camera, result.BlendWeight);
                    }
                    if (result.BlendWeight < 0.5f)
                    {
                        result.Shot.Focus = from.Shot.Focus;
                        result.Shot.bDriveFocus = from.Shot.bDriveFocus;
                        result.FocusActorIndex = from.FocusActorIndex;
                        result.Shot.Handheld = from.Shot.Handheld;
                    }
                }
                return;
            }
        }
    }

    void TimelineEvaluator::Evaluate(const Timeline& timeline, TimelineTick tick, EvaluatedFrame& outFrame)
    {
        outFrame.Tick = tick;
        outFrame.Camera = EvaluatedCamera{};
        outFrame.Env = EvaluatedEnv{};
        outFrame.Post = EvaluatedPost{};
        outFrame.Actors.clear();
        outFrame.Actors.resize(timeline.Actors.size());
        outFrame.Subtitles.clear();
        Container::VariableArray<LastEndedClip> lastEndedByActor;

        for (size_t i = 0; i < timeline.Tracks.size(); ++i)
        {
            const auto& track = timeline.Tracks[i];
            const auto index = static_cast<int32_t>(i);
            switch (track.Kind)
            {
            case TimelineTrackKind::Transform:
            {
                const auto& transform = track.Transform;
                const auto actorIndex = timeline.FindActorIndex(transform.Actor);
                if (actorIndex >= 0)
                {
                    auto& actor = outFrame.Actors[actorIndex];
                    if (SampleIfKeyed(transform.Position, tick, actor.Position, actor.bHasPosition))
                    {
                        actor.PositionSpace = transform.Space;
                    }
                    if (SampleIfKeyed(transform.Rotation, tick, actor.Rotation, actor.bHasRotation))
                    {
                        actor.RotationSpace = transform.Space;
                    }
                }
                break;
            }
            case TimelineTrackKind::Visibility:
            {
                const auto actorIndex = timeline.FindActorIndex(track.Visibility.Actor);
                if (actorIndex >= 0)
                {
                    auto& actor = outFrame.Actors[actorIndex];
                    SampleIfKeyed(track.Visibility.Keys, tick, actor.bVisible, actor.bHasVisibility);
                }
                break;
            }
            case TimelineTrackKind::Animation:
            {
                const auto actorIndex = timeline.FindActorIndex(track.Animation.Actor);
                if (actorIndex >= 0 && !track.Animation.Clips.empty())
                {
                    if (lastEndedByActor.empty())
                    {
                        lastEndedByActor.resize(outFrame.Actors.size());
                    }
                    auto& actor = outFrame.Actors[actorIndex];
                    actor.bHasAnimation = true;
                    EvaluateAnimation(track.Animation, index, tick, actor, lastEndedByActor[actorIndex]);
                }
                break;
            }
            case TimelineTrackKind::Env:
            {
                auto& env = outFrame.Env;
                SampleIfKeyed(track.Env.SunAltitudeDegrees, tick, env.SunAltitudeDegrees, env.bHasSunAltitude);
                SampleIfKeyed(track.Env.SunAzimuthDegrees, tick, env.SunAzimuthDegrees, env.bHasSunAzimuth);
                SampleIfKeyed(track.Env.Fog, tick, env.Fog, env.bHasFog);
                SampleIfKeyed(track.Env.TimeOfDayHours, tick, env.TimeOfDayHours, env.bHasTimeOfDay);
                SampleIfKeyed(track.Env.RainIntensity, tick, env.RainIntensity, env.bHasRainIntensity);
                SampleIfKeyed(track.Env.CloudCover, tick, env.CloudCover, env.bHasCloudCover);
                break;
            }
            case TimelineTrackKind::Post:
            {
                auto& post = outFrame.Post;
                SampleIfKeyed(track.Post.ExposureCompensation, tick, post.ExposureCompensation, post.bHasExposureCompensation);
                if (!track.Post.Profile.empty())
                {
                    post.ProfileTrackIndex = index;
                }
                break;
            }
            case TimelineTrackKind::Subtitle:
                for (size_t j = 0; j < track.Subtitle.Cues.size(); ++j)
                {
                    const auto& cue = track.Subtitle.Cues[j];
                    if (cue.Tick <= tick && cue.Duration > 0 && TickDistance(cue.Tick, tick) < static_cast<uint64_t>(cue.Duration))
                    {
                        outFrame.Subtitles.push_back({index, static_cast<int32_t>(j)});
                    }
                }
                break;
            default:
                break;
            }
        }
        // 同じアクターの全トラックで重みが正のクリップがないときだけ、直前の終端の姿勢を保つ。
        for (size_t i = 0; i < lastEndedByActor.size(); ++i)
        {
            const auto& lastEnded = lastEndedByActor[i];
            auto& actor = outFrame.Actors[i];
            if (lastEnded.Clip && actor.Clips.empty())
            {
                const auto& clip = *lastEnded.Clip;
                const float seconds = EvaluateClipTime(clip, TickDistance(clip.Start, clip.End));
                actor.Clips.push_back({lastEnded.TrackIndex, lastEnded.ClipIndex, seconds, 1.0f, clip.Clip});
            }
        }
        // 注視対象はカメラより後のトラックでも動かせる。
        EvaluateCamera(timeline, outFrame);
    }

    void TimelineEvaluator::CollectEvents(const Timeline& timeline, TimelineTick fromTick, TimelineTick toTick,
                                         Container::VariableArray<TimelineEventRef>& outEvents)
    {
        outEvents.clear();
        if (fromTick >= toTick)
        {
            return;
        }
        for (size_t i = 0; i < timeline.Tracks.size(); ++i)
        {
            const auto& track = timeline.Tracks[i];
            const auto collect = [&](const auto& items)
            {
                for (size_t j = 0; j < items.size(); ++j)
                {
                    const TimelineTick tick = items[j].Tick;
                    if (fromTick <= tick && tick < toTick)
                    {
                        outEvents.push_back({tick, static_cast<uint32_t>(i), static_cast<uint32_t>(j), track.Kind});
                    }
                }
            };
            switch (track.Kind)
            {
            case TimelineTrackKind::Event:     collect(track.Event.Events); break;
            case TimelineTrackKind::Audio:     collect(track.Audio.Cues); break;
            case TimelineTrackKind::Control:   collect(track.Control.Ops); break;
            case TimelineTrackKind::Lifecycle: collect(track.Lifecycle.Keys); break;
            default: break;
            }
        }
        std::sort(outEvents.begin(), outEvents.end(), [](const TimelineEventRef& a, const TimelineEventRef& b)
        {
            if (a.Tick != b.Tick)
            {
                return a.Tick < b.Tick;
            }
            if (a.TrackIndex != b.TrackIndex)
            {
                return a.TrackIndex < b.TrackIndex;
            }
            return a.ItemIndex < b.ItemIndex;
        });
    }
}

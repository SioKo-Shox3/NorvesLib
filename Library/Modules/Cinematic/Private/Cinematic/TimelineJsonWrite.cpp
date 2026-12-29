// tick の範囲を確認し、ルートと control のラベルを名前のバイト順に並べて形式バージョン 1 の JSON に書き出す。
#include "Cinematic/TimelineJson.h"
#include "Cinematic/TimelineJsonNames.h"
#include "Text/JsonWriter.h"

#include <algorithm>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        using Core::JsonWriter;

        class TimelineJsonWriter : public JsonWriter
        {
        public:
            TimelineJsonWriter() : JsonWriter(true) {}

            void WriteTick(const char* field, TimelineTick tick)
            {
                if (IsTimelineTickInRange(tick))
                    WriteInt64(field, tick);
                else
                    m_bTickOutOfRange = true;
            }

            void WriteOptionalTick(const char* field, TimelineTick tick, TimelineTick defaultValue)
            {
                if (tick != defaultValue)
                    WriteTick(field, tick);
            }

            bool CanSave() const { return !m_bTickOutOfRange && IsComplete(); }

        private:
            bool m_bTickOutOfRange = false;
        };

        template <typename T, typename WriteFields>
        void WriteObjects(TimelineJsonWriter& writer, const char* field, const Container::VariableArray<T>& entries,
                          WriteFields writeFields)
        {
            writer.BeginArray(field);
            for (const auto& entry : entries)
            {
                writer.BeginObject();
                writeFields(writer, entry);
                writer.EndObject();
            }
            writer.EndArray();
        }

        void WriteStrings(JsonWriter& writer, const char* field, const Container::VariableArray<Container::String>& values)
        {
            writer.BeginArray(field);
            for (const auto& value : values)
                writer.WriteStringElement(value);
            writer.EndArray();
        }

        template <typename T, typename WriteValue>
        void WriteMap(TimelineJsonWriter& writer, const char* field, const Container::VariableArray<T>& entries,
                      Container::String T::*name, WriteValue writeValue)
        {
            Container::VariableArray<const T*> sorted;
            sorted.reserve(entries.size());
            for (const auto& entry : entries)
                sorted.push_back(&entry);

            std::stable_sort(sorted.begin(), sorted.end(), [name](const T* lhs, const T* rhs)
            {
                return lhs->*name < rhs->*name;
            });

            writer.BeginObject(field);
            for (const T* entry : sorted)
            {
                const auto& key = entry->*name;
                // JsonWriter の欄名は NUL 終端なので、途中に NUL があれば切り詰めずエラーにする。
                writeValue(writer, key.find('\0') == Container::String::npos ? key.c_str() : nullptr, *entry);
            }
            writer.EndObject();
        }

        void WriteLabels(TimelineJsonWriter& writer, const Container::VariableArray<TimelineLabel>& labels)
        {
            WriteMap(writer, "labels", labels, &TimelineLabel::Name,
                     [](TimelineJsonWriter& output, const char* key, const TimelineLabel& label)
                     {
                         output.WriteTick(key, label.Tick);
                     });
        }

        void WriteOptionalNumber(JsonWriter& writer, const char* field, float value, float defaultValue)
        {
            if (value != defaultValue)
                writer.WriteNumber(field, value);
        }

        void WriteOptionalInt(JsonWriter& writer, const char* field, int64_t value, int64_t defaultValue)
        {
            if (value != defaultValue)
                writer.WriteInt64(field, value);
        }

        template <typename T>
        void WriteOptionalEnum(JsonWriter& writer, const char* field, T value, T defaultValue)
        {
            if (value != defaultValue)
                writer.WriteString(field, ToTimelineJsonName(value));
        }

        void WriteNonEmptyString(JsonWriter& writer, const char* field, const Container::String& value)
        {
            if (!value.empty())
                writer.WriteString(field, value);
        }

        void WriteValue(JsonWriter& writer, const char* field, float value)
        {
            writer.WriteNumber(field, value);
        }

        void WriteValue(JsonWriter& writer, const char* field, bool value)
        {
            writer.WriteBool(field, value);
        }

        void WriteValue(JsonWriter& writer, const char* field, const Math::Vector3& value)
        {
            writer.BeginArray(field);
            writer.WriteNumberElement(value.x);
            writer.WriteNumberElement(value.y);
            writer.WriteNumberElement(value.z);
            writer.EndArray();
        }

        void WriteValue(JsonWriter& writer, const char* field, const Math::Quaternion& value)
        {
            writer.BeginArray(field);
            writer.WriteNumberElement(value.x);
            writer.WriteNumberElement(value.y);
            writer.WriteNumberElement(value.z);
            writer.WriteNumberElement(value.w);
            writer.EndArray();
        }

        void WriteOptionalTriple(JsonWriter& writer, const char* field, const float (&value)[3],
                                 const float (&defaultValue)[3])
        {
            if (value[0] != defaultValue[0] || value[1] != defaultValue[1] || value[2] != defaultValue[2])
                WriteValue(writer, field, Math::Vector3{value[0], value[1], value[2]});
        }

        void WriteTangent(JsonWriter& writer, const char* field, const TimelineBezierHandle& value,
                          const TimelineBezierHandle& defaultValue)
        {
            if (value.X != defaultValue.X || value.Y != defaultValue.Y)
            {
                writer.BeginArray(field);
                writer.WriteNumberElement(value.X);
                writer.WriteNumberElement(value.Y);
                writer.EndArray();
            }
        }

        template <typename T, TimelineInterp DefaultInterp>
        void WriteKey(TimelineJsonWriter& writer, const TimelineKey<T>& key)
        {
            const TimelineKey<T> defaults{};
            writer.WriteTick("t", key.Tick);
            WriteValue(writer, "v", key.Value);
            WriteOptionalEnum(writer, "interp", key.Interp, DefaultInterp);
            WriteOptionalEnum(writer, "ease", key.Ease, defaults.Ease);
            WriteTangent(writer, "tin", key.TangentIn, TimelineDefaultTangentIn);
            WriteTangent(writer, "tout", key.TangentOut, TimelineDefaultTangentOut);
        }

        template <TimelineInterp DefaultInterp = TimelineInterp::Linear, typename T>
        void WriteChannel(TimelineJsonWriter& writer, const char* field, const TimelineChannel<T>& channel)
        {
            if (!channel.IsEmpty())
                WriteObjects(writer, field, channel.Keys, WriteKey<T, DefaultInterp>);
        }

        void WriteActor(JsonWriter& writer, const TimelineActor& actor)
        {
            const TimelineActor defaults{};
            writer.WriteString("name", actor.Name);
            WriteOptionalEnum(writer, "source", actor.Source, defaults.Source);
            WriteNonEmptyString(writer, "asset", actor.Asset);
            WriteOptionalEnum(writer, "onEnd", actor.OnEnd, defaults.OnEnd);
        }

        void WriteBlend(TimelineJsonWriter& writer, const TimelineShotBlend& blend)
        {
            const TimelineShotBlend defaults{};
            if (blend.Mode == defaults.Mode && blend.Duration == defaults.Duration && blend.Curve == defaults.Curve)
                return;

            writer.BeginObject("blendIn");
            WriteOptionalEnum(writer, "mode", blend.Mode, defaults.Mode);
            writer.WriteOptionalTick("duration", blend.Duration, defaults.Duration);
            WriteOptionalEnum(writer, "curve", blend.Curve, defaults.Curve);
            writer.EndObject();
        }

        void WriteLookAt(JsonWriter& writer, const TimelineShotLookAt& lookAt)
        {
            if (!lookAt.bEnabled)
                return;
            writer.BeginObject("lookAt");
            writer.WriteString("actor", lookAt.Actor);
            if (lookAt.Offset != TimelineShotLookAt{}.Offset)
                WriteValue(writer, "offset", lookAt.Offset);
            writer.EndObject();
        }

        void WriteFocus(TimelineJsonWriter& writer, const TimelineShotFocus& focus)
        {
            const TimelineShotFocus defaults{};
            if (focus.Mode == defaults.Mode)
                return;
            writer.BeginObject("focus");
            writer.WriteString("mode", ToTimelineJsonName(focus.Mode));
            WriteNonEmptyString(writer, "actor", focus.Actor);
            if (focus.Offset != defaults.Offset)
                WriteValue(writer, "offset", focus.Offset);
            if (focus.Point != defaults.Point)
                WriteValue(writer, "point", focus.Point);
            WriteChannel(writer, "distance", focus.Distance);
            writer.EndObject();
        }

        void WriteHandheld(JsonWriter& writer, const HandheldSettings& settings)
        {
            constexpr HandheldSettings defaults{};
            writer.BeginObject("handheld");
            WriteOptionalInt(writer, "seed", settings.Seed, defaults.Seed);
            WriteOptionalNumber(writer, "pitchAmplitudeDegrees", settings.PitchAmplitudeDegrees, defaults.PitchAmplitudeDegrees);
            WriteOptionalNumber(writer, "yawAmplitudeDegrees", settings.YawAmplitudeDegrees, defaults.YawAmplitudeDegrees);
            WriteOptionalNumber(writer, "rollAmplitudeDegrees", settings.RollAmplitudeDegrees, defaults.RollAmplitudeDegrees);
            WriteOptionalTriple(writer, "positionAmplitudeMeters", settings.PositionAmplitudeMeters, defaults.PositionAmplitudeMeters);
            WriteOptionalNumber(writer, "frequencyHz", settings.FrequencyHz, defaults.FrequencyHz);
            WriteOptionalInt(writer, "octaves", settings.Octaves, defaults.Octaves);
            WriteOptionalNumber(writer, "lacunarity", settings.Lacunarity, defaults.Lacunarity);
            WriteOptionalNumber(writer, "gain", settings.Gain, defaults.Gain);
            writer.EndObject();
        }

        void WriteShot(TimelineJsonWriter& writer, const TimelineCameraShot& shot)
        {
            const TimelineCameraShot defaults{};
            writer.WriteTick("start", shot.Start);
            writer.WriteTick("end", shot.End);
            WriteBlend(writer, shot.BlendIn);
            WriteChannel(writer, "position", shot.Position);
            WriteChannel(writer, "rotation", shot.Rotation);
            WriteLookAt(writer, shot.LookAt);
            WriteChannel(writer, "focalLengthMm", shot.FocalLengthMm);
            WriteChannel(writer, "aperture", shot.Aperture);
            WriteChannel(writer, "exposureEV100", shot.ExposureEV100);
            WriteFocus(writer, shot.Focus);
            if (shot.bHasHandheld)
                WriteHandheld(writer, shot.Handheld);
            WriteChannel(writer, "letterbox", shot.Letterbox);
            WriteOptionalNumber(writer, "letterboxAspect", shot.LetterboxAspect, defaults.LetterboxAspect);
            WriteChannel(writer, "fade", shot.Fade);
            WriteOptionalTriple(writer, "fadeColor", shot.FadeColor, defaults.FadeColor);
        }

        void WriteAnimationClip(TimelineJsonWriter& writer, const TimelineAnimationClip& clip)
        {
            const TimelineAnimationClip defaults{};
            writer.WriteTick("start", clip.Start);
            writer.WriteTick("end", clip.End);
            writer.WriteString("clip", clip.Clip);
            WriteOptionalNumber(writer, "clipStart", clip.ClipStartSeconds, defaults.ClipStartSeconds);
            WriteOptionalNumber(writer, "clipEnd", clip.ClipEndSeconds, defaults.ClipEndSeconds);
            WriteOptionalNumber(writer, "rate", clip.Rate, defaults.Rate);
            writer.WriteOptionalTick("blendIn", clip.BlendIn, defaults.BlendIn);
            writer.WriteOptionalTick("blendOut", clip.BlendOut, defaults.BlendOut);
            if (clip.bLoop != defaults.bLoop)
                writer.WriteBool("loop", clip.bLoop);
        }

        void WriteVideoClip(TimelineJsonWriter& writer, const TimelineVideoClip& clip)
        {
            const TimelineVideoClip defaults{};
            writer.WriteTick("start", clip.Start);
            writer.WriteTick("end", clip.End);
            writer.WriteString("video", clip.Video);
            WriteOptionalNumber(writer, "volume", clip.Volume, defaults.Volume);
            writer.WriteOptionalTick("fadeIn", clip.FadeIn, defaults.FadeIn);
            writer.WriteOptionalTick("fadeOut", clip.FadeOut, defaults.FadeOut);
        }

        void WriteAudioCue(TimelineJsonWriter& writer, const TimelineAudioCue& cue)
        {
            const TimelineAudioCue defaults{};
            writer.WriteTick("t", cue.Tick);
            writer.WriteString("clip", cue.Clip);
            WriteOptionalNumber(writer, "volume", cue.Volume, defaults.Volume);
            WriteOptionalEnum(writer, "onSkip", cue.OnSkip, defaults.OnSkip);
        }

        void WriteSubtitleCue(TimelineJsonWriter& writer, const TimelineSubtitleCue& cue)
        {
            writer.WriteTick("t", cue.Tick);
            writer.WriteTick("duration", cue.Duration);
            writer.WriteString("textId", cue.TextId);
        }

        void WriteEventArg(JsonWriter& writer, const char* key, const TimelineEventArg& arg)
        {
            switch (arg.Type)
            {
            case TimelineEventArgType::String:
                writer.WriteString(key, arg.StringValue);
                break;
            case TimelineEventArgType::Number:
                writer.WriteNumber(key, arg.NumberValue);
                break;
            case TimelineEventArgType::Bool:
                writer.WriteBool(key, arg.bBoolValue);
                break;
            }
        }

        void WriteEvent(TimelineJsonWriter& writer, const TimelineEvent& event)
        {
            writer.WriteTick("t", event.Tick);
            writer.WriteString("name", event.Name);
            if (!event.Args.empty())
                WriteMap(writer, "args", event.Args, &TimelineEventArg::Key, WriteEventArg);
            writer.WriteString("onSkip", ToTimelineJsonName(event.OnSkip));
        }

        void WriteControlOp(TimelineJsonWriter& writer, const TimelineControlOp& op)
        {
            writer.WriteTick("t", op.Tick);
            writer.WriteString("op", ToTimelineJsonName(op.Op));
            WriteNonEmptyString(writer, "key", op.Key);
            if (!op.Targets.empty())
            {
                WriteMap(writer, "targets", op.Targets, &TimelineBranchTarget::Value,
                         [](JsonWriter& output, const char* key, const TimelineBranchTarget& target)
                         {
                             output.WriteString(key, target.Label);
                         });
            }
            WriteNonEmptyString(writer, "default", op.DefaultLabel);
            WriteNonEmptyString(writer, "target", op.Label);
        }

        void WriteLifecycleKey(TimelineJsonWriter& writer, const TimelineLifecycleKey& key)
        {
            writer.WriteTick("t", key.Tick);
            writer.WriteString("action", ToTimelineJsonName(key.Action));
            writer.WriteString("actor", key.Actor);
        }

        void WriteTrack(TimelineJsonWriter& writer, const TimelineTrack& track)
        {
            writer.BeginObject();
            writer.WriteString("kind", ToTimelineJsonName(track.Kind));
            writer.WriteString("name", track.Name);
            switch (track.Kind)
            {
            case TimelineTrackKind::Camera:
                WriteObjects(writer, "shots", track.Camera.Shots, WriteShot);
                break;
            case TimelineTrackKind::Transform:
                writer.WriteString("actor", track.Transform.Actor);
                WriteOptionalEnum(writer, "space", track.Transform.Space, TimelineTransformTrack{}.Space);
                WriteChannel(writer, "position", track.Transform.Position);
                WriteChannel(writer, "rotation", track.Transform.Rotation);
                break;
            case TimelineTrackKind::Visibility:
                writer.WriteString("actor", track.Visibility.Actor);
                WriteChannel(writer, "keys", track.Visibility.Keys);
                break;
            case TimelineTrackKind::Animation:
                writer.WriteString("actor", track.Animation.Actor);
                WriteObjects(writer, "clips", track.Animation.Clips, WriteAnimationClip);
                break;
            case TimelineTrackKind::Env:
                WriteChannel<TimelineInterp::Step>(writer, "sunAltitude", track.Env.SunAltitudeDegrees);
                WriteChannel<TimelineInterp::Step>(writer, "sunAzimuth", track.Env.SunAzimuthDegrees);
                WriteChannel<TimelineInterp::Step>(writer, "fog", track.Env.Fog);
                WriteChannel<TimelineInterp::Step>(writer, "timeOfDay", track.Env.TimeOfDayHours);
                WriteChannel<TimelineInterp::Step>(writer, "rain", track.Env.RainIntensity);
                WriteChannel<TimelineInterp::Step>(writer, "cloudCover", track.Env.CloudCover);
                break;
            case TimelineTrackKind::Post:
                WriteChannel(writer, "exposureCompensation", track.Post.ExposureCompensation);
                WriteNonEmptyString(writer, "profile", track.Post.Profile);
                break;
            case TimelineTrackKind::Audio:
                WriteObjects(writer, "cues", track.Audio.Cues, WriteAudioCue);
                break;
            case TimelineTrackKind::Subtitle:
                WriteObjects(writer, "cues", track.Subtitle.Cues, WriteSubtitleCue);
                break;
            case TimelineTrackKind::Event:
                WriteObjects(writer, "events", track.Event.Events, WriteEvent);
                break;
            case TimelineTrackKind::Control:
                if (!track.Control.Labels.empty())
                    WriteLabels(writer, track.Control.Labels);
                WriteObjects(writer, "ops", track.Control.Ops, WriteControlOp);
                break;
            case TimelineTrackKind::Lifecycle:
                WriteObjects(writer, "keys", track.Lifecycle.Keys, WriteLifecycleKey);
                break;
            case TimelineTrackKind::VideoClip:
                WriteObjects(writer, "clips", track.Video.Clips, WriteVideoClip);
                break;
            }
            writer.EndObject();
        }
    }

    /// 書き出す tick が範囲外の場合、または JSON の構築に失敗した場合は、outText を空にして false を返す。
    bool WriteTimelineJson(const Timeline& timeline, Container::String& outText)
    {
        TimelineJsonWriter writer;
        writer.BeginObject();
        writer.WriteInt64("formatVersion", TimelineFormatVersion);
        writer.WriteString("id", timeline.Id);
        writer.WriteInt64("ticksPerSecond", TimelineTicksPerSecond);
        writer.WriteInt64("frameRate", timeline.FrameRate);
        writer.WriteTick("duration", timeline.Duration);
        writer.WriteInt64("seed", timeline.Seed);
        writer.BeginObject("requires");
        WriteStrings(writer, "models", timeline.Requires.Models);
        WriteStrings(writer, "clips", timeline.Requires.Clips);
        WriteStrings(writer, "audio", timeline.Requires.Audio);
        if (!timeline.Requires.Videos.empty())
            WriteStrings(writer, "videos", timeline.Requires.Videos);
        writer.EndObject();
        WriteObjects(writer, "actors", timeline.Actors, WriteActor);
        writer.BeginArray("tracks");
        for (const auto& track : timeline.Tracks)
            WriteTrack(writer, track);
        writer.EndArray();
        WriteLabels(writer, timeline.Labels);
        writer.EndObject();

        if (!writer.CanSave())
        {
            outText.clear();
            return false;
        }
        outText = writer.ToString();
        outText += "\n";
        return true;
    }
}

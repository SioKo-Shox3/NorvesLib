// タイムライン JSON を読み、クリップの終了時刻を補い、読み込みと lint の診断に入力の添字と行番号を付ける。
#include "Cinematic/TimelineJson.h"
#include "Cinematic/TimelineJsonLineMap.h"
#include "Cinematic/TimelineJsonNames.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <type_traits>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        using Container::String;
        using Container::VariableArray;
        using Core::JsonDocument;
        using Core::JsonValue;

        // ±(2^53 + 1) だけは、整数の範囲外なのに double で範囲の端に丸まる。
        // この整数トークンだけに .0 を補い、数としての値を保ったまま IsIntegerLiteral で区別する。
        // 書き換えが生じるまで入力のコピーは作らない。
        template <typename Input, typename Buffer>
        void MarkRoundedIntegers(const Input& input, Buffer& buffer)
        {
            constexpr char digits[] = "9007199254740993";
            size_t copied = 0;
            size_t i = 0;
            while (i < input.size())
            {
                const auto ch = input[i++];
                if (ch == '"')
                {
                    while (i < input.size())
                    {
                        const auto unit = input[i++];
                        if (unit == '"')
                            break;
                        if (unit == '\\' && i < input.size())
                            ++i;
                    }
                    continue;
                }
                if (ch < '0' || ch > '9')
                    continue;

                const size_t start = i - 1;
                while (i < input.size())
                {
                    const auto unit = input[i];
                    if ((unit < '0' || unit > '9') && unit != '.' && unit != 'e' && unit != 'E' &&
                        unit != '+' && unit != '-')
                        break;
                    ++i;
                }
                if (i - start == sizeof(digits) - 1 && std::equal(digits, digits + sizeof(digits) - 1, input.data() + start))
                {
                    for (; copied < i; ++copied)
                        buffer.push_back(input[copied]);
                    buffer.push_back('.');
                    buffer.push_back('0');
                }
            }
            if (copied != 0)
            {
                for (; copied < input.size(); ++copied)
                    buffer.push_back(input[copied]);
            }
        }

        template <typename Input>
        uint32_t ParseErrorLine(const Input& input, const String& error)
        {
            constexpr char marker[] = " at position ";
            const size_t found = error.FindLast(marker, sizeof(marker) - 1);
            if (found == String::npos)
                return 0;
            const char* end = error.data() + error.size();
            size_t position;
            const char* digits = error.data() + (found + sizeof(marker) - 1);
            const auto [next, status] = std::from_chars(digits, end, position);
            if (status != std::errc{} || next != end)
                return 0;

            const size_t limit = std::min(position, input.size());
            uint64_t line = 1;
            for (size_t i = 0; i < limit;)
            {
                const size_t length = GetTimelineJsonLineBreakLength(input, i);
                if (length != 0)
                    ++line;
                i += length != 0 ? length : 1;
            }
            return line <= UINT32_MAX ? static_cast<uint32_t>(line) : 0;
        }

        String MemberPath(const String& parent, const String& name)
        {
            return parent.empty() ? name : parent + TEXT(".") + name;
        }

        void RestoreInputTrackIndex(String& path, const VariableArray<size_t>& inputIndices)
        {
            constexpr char prefix[] = "tracks[";
            if (path.find(prefix) != 0)
                return;
            const char* first = path.data() + sizeof(prefix) - 1;
            const char* end = path.data() + path.size();
            size_t index;
            const auto [next, error] = std::from_chars(first, end, index);
            if (error != std::errc{} || next == end || *next != ']' ||
                (next + 1 != end && next[1] != '.' && next[1] != '['))
                return;
            if (index >= inputIndices.size() || inputIndices[index] == index)
                return;
            char number[32];
            std::snprintf(number, sizeof(number), "%zu", inputIndices[index]);
            path.replace(sizeof(prefix) - 1, next - first, number);
        }

        template <typename T>
        struct Field
        {
            const char* Name;
            T& Destination;
            bool IsRequired;
            bool Seen = false;
        };

        template <typename T>
        Field<T> Required(const char* name, T& destination) { return {name, destination, true}; }

        template <typename T>
        Field<T> Optional(const char* name, T& destination) { return {name, destination, false}; }

        struct TickRate {};

        // 入力可能な tick の範囲外を使い、ルートを読み終えてから省略された end を埋める。
        constexpr TimelineTick OmittedClipEnd = TimelineMaxAbsTick + 1;

        struct Reader
        {
            JsonValue Value;
            String Path;
            TimelineDiagnostics& Diagnostics;
            VariableArray<size_t>& InputTrackIndices;
            const TimelineJsonLineMap& Lines;
            uint32_t Node;
            bool bEnvTrack = false;

            Reader Member(size_t index) const
            {
                return {Value.GetMemberValue(index), MemberPath(Path, Value.GetMemberName(index)),
                        Diagnostics, InputTrackIndices, Lines, Lines.GetChild(Node, index), bEnvTrack};
            }

            Reader Element(size_t index) const
            {
                char suffix[32];
                std::snprintf(suffix, sizeof(suffix), "[%zu]", index);
                return {Value.GetArrayElement(index), Path + suffix, Diagnostics, InputTrackIndices, Lines, Lines.GetChild(Node, index), bEnvTrack};
            }

            void Error(const String& path, const String& message) const
            {
                Diagnostics.AddError(path, message);
                Diagnostics.Entries.back().Line = Lines.GetLine(Node);
            }

            void Error(const String& message) const { Error(Path, message); }

            void Warning(const String& message) const
            {
                Diagnostics.AddWarning(Path, message);
                Diagnostics.Entries.back().Line = Lines.GetLine(Node);
            }

            bool IsObject() const
            {
                if (Value.IsObject())
                    return true;
                Error(TEXT("オブジェクトが必要です"));
                return false;
            }

            bool IsArray() const
            {
                if (Value.IsArray())
                    return true;
                Error(TEXT("配列が必要です"));
                return false;
            }

            void Missing(const char* name) const
            {
                Error(MemberPath(Path, name), TEXT("必須の欄がありません"));
            }

            // 版と種別は入力順にかかわらず先に確定する。同名の指定が食い違えば形式を決められない。
            template <typename T>
            bool ReadSelector(const char* name, T& result, size_t& lastIndex) const
            {
                if (!IsObject())
                    return false;
                bool seen = false;
                bool valid = true;
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    if (Value.GetMemberName(i) != name)
                        continue;
                    const Reader child = Member(i);
                    T next{};
                    if (!child.Read(next))
                        valid = false;
                    else if (seen && result != next)
                    {
                        child.Error(TEXT("同じ欄に異なる値が指定されています"));
                        valid = false;
                    }
                    result = std::move(next);
                    lastIndex = i;
                    seen = true;
                }
                if (!seen)
                    Missing(name);
                return seen && valid;
            }

            template <typename T>
            bool ReadField(const String& name, Field<T>& field) const
            {
                if (name != field.Name)
                    return false;
                field.Seen = true;
                Read(field.Destination);
                return true;
            }

            template <typename... Fields>
            void ReadMembers(const char* selector, Fields... fields) const
            {
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    const auto& name = Value.GetMemberName(i);
                    if (selector && name == selector)
                        continue;
                    const Reader child = Member(i);
                    if (!(child.ReadField(name, fields) || ...))
                        child.Warning(TEXT("知らない欄 \"") + name + TEXT("\" を捨てた"));
                }
                auto checkPresence = [this](const auto& field)
                {
                    if (field.IsRequired && !field.Seen)
                        Missing(field.Name);
                };
                (checkPresence(fields), ...);
            }

            template <typename... Fields>
            void Object(Fields... fields) const
            {
                if (IsObject())
                    ReadMembers(nullptr, fields...);
            }

            bool Read(String& out) const
            {
                if (!Value.IsString())
                {
                    Error(TEXT("文字列が必要です"));
                    return false;
                }
                out = Value.AsString();
                return true;
            }

            void Read(bool& out) const
            {
                if (Value.IsBoolean())
                    out = Value.AsBool();
                else
                    Error(TEXT("真偽値が必要です"));
            }

            bool Read(double& out) const
            {
                if (!Value.IsNumber() || !std::isfinite(Value.AsNumber()))
                {
                    Error(TEXT("有限の数が必要です"));
                    return false;
                }
                out = Value.AsNumber();
                return true;
            }

            void Read(float& out) const
            {
                double number;
                if (!Read(number))
                    return;
                const float rounded = static_cast<float>(number);
                if (std::isfinite(rounded))
                    out = rounded;
                else
                    Error(TEXT("数が float の有限範囲を超えています"));
            }

            bool Read(TimelineTick& out) const
            {
                constexpr double limit = static_cast<double>(TimelineMaxAbsTick);
                const double number = Value.AsNumber();
                if (!Value.IsIntegerLiteral() || !std::isfinite(number) || std::abs(number) > limit)
                {
                    Error(TEXT("絶対値が 2^53 以下の整数が必要です"));
                    return false;
                }
                out = static_cast<TimelineTick>(number);
                return true;
            }

            void Read(uint32_t& out) const
            {
                TimelineTick number;
                if (!Read(number))
                    return;
                if (number < 0 || number > UINT32_MAX)
                    Error(TEXT("0 から 4294967295 までの整数が必要です"));
                else
                    out = static_cast<uint32_t>(number);
            }

            void Read(TickRate&) const
            {
                TimelineTick rate;
                if (Read(rate) && rate != TimelineTicksPerSecond)
                    Error(TEXT("ticksPerSecond には 48000 を指定してください"));
            }

            template <typename Enum> requires std::is_enum_v<Enum>
            void Read(Enum& out) const
            {
                if (!Value.IsString())
                    Error(TEXT("列挙値を表す文字列が必要です"));
                else if (!TryParseTimelineJsonName(Value.AsString(), out))
                    Error(TEXT("知らない列挙値 \"") + Value.AsString() + TEXT("\" です"));
            }

            template <size_t N>
            void Read(float (&out)[N]) const
            {
                if (!IsArray())
                    return;
                if (Value.GetArraySize() != N)
                {
                    char count[24];
                    std::snprintf(count, sizeof(count), "%zu", N);
                    Error(String(count) + TEXT(" 個の数を持つ配列が必要です"));
                    return;
                }
                for (size_t i = 0; i < N; ++i)
                    Element(i).Read(out[i]);
            }

            void Read(Math::Vector3& out) const
            {
                float values[3]{};
                Read(values);
                out = {values[0], values[1], values[2]};
            }

            void Read(Math::Quaternion& out) const
            {
                float values[4]{};
                Read(values);
                out = {values[0], values[1], values[2], values[3]};
            }

            void Read(TimelineBezierHandle& out) const
            {
                float values[2]{};
                Read(values);
                out = {values[0], values[1]};
            }

            template <typename T>
            void Read(VariableArray<T>& out) const
            {
                if (!IsArray())
                    return;
                out.clear();
                out.reserve(Value.GetArraySize());
                for (size_t i = 0; i < Value.GetArraySize(); ++i)
                    Element(i).Read(out.emplace_back());
            }

            template <typename T>
            void Read(TimelineKey<T>& key) const
            {
                if (bEnvTrack)
                    key.Interp = TimelineInterp::Step;
                Object(Required("t", key.Tick), Required("v", key.Value), Optional("interp", key.Interp),
                       Optional("ease", key.Ease), Optional("tin", key.TangentIn), Optional("tout", key.TangentOut));
            }

            template <typename T>
            void Read(TimelineChannel<T>& channel) const { Read(channel.Keys); }

            void Read(TimelineRequires& assets) const
            {
                Object(Required("models", assets.Models), Required("clips", assets.Clips), Required("audio", assets.Audio),
                       Optional("videos", assets.Videos));
            }

            void Read(TimelineActor& actor) const
            {
                Object(Required("name", actor.Name), Optional("source", actor.Source),
                       Optional("asset", actor.Asset), Optional("onEnd", actor.OnEnd));
            }

            void Read(TimelineShotBlend& blend) const
            {
                Object(Optional("mode", blend.Mode), Optional("duration", blend.Duration), Optional("curve", blend.Curve));
            }

            void Read(TimelineShotLookAt& lookAt) const
            {
                lookAt.bEnabled = true;
                Object(Required("actor", lookAt.Actor), Optional("offset", lookAt.Offset));
            }

            void Read(TimelineShotFocus& focus) const
            {
                Object(Required("mode", focus.Mode), Optional("actor", focus.Actor), Optional("offset", focus.Offset),
                       Optional("point", focus.Point), Optional("distance", focus.Distance));
            }

            void Read(HandheldSettings& settings) const
            {
                Object(Optional("seed", settings.Seed), Optional("pitchAmplitudeDegrees", settings.PitchAmplitudeDegrees),
                       Optional("yawAmplitudeDegrees", settings.YawAmplitudeDegrees),
                       Optional("rollAmplitudeDegrees", settings.RollAmplitudeDegrees),
                       Optional("positionAmplitudeMeters", settings.PositionAmplitudeMeters),
                       Optional("frequencyHz", settings.FrequencyHz), Optional("octaves", settings.Octaves),
                       Optional("lacunarity", settings.Lacunarity), Optional("gain", settings.Gain));
            }

            void Read(TimelineCameraShot& shot) const
            {
                shot.bHasHandheld = Value.HasMember("handheld");
                Object(Required("start", shot.Start), Required("end", shot.End), Optional("blendIn", shot.BlendIn),
                       Optional("position", shot.Position), Optional("rotation", shot.Rotation), Optional("lookAt", shot.LookAt),
                       Optional("focalLengthMm", shot.FocalLengthMm), Optional("aperture", shot.Aperture),
                       Optional("exposureEV100", shot.ExposureEV100), Optional("focus", shot.Focus),
                       Optional("handheld", shot.Handheld), Optional("letterbox", shot.Letterbox),
                       Optional("letterboxAspect", shot.LetterboxAspect), Optional("fade", shot.Fade), Optional("fadeColor", shot.FadeColor));
            }

            void Read(TimelineAnimationClip& clip) const
            {
                if (!Value.HasMember("end"))
                    clip.End = OmittedClipEnd;
                Object(Required("start", clip.Start), Optional("end", clip.End), Required("clip", clip.Clip),
                       Optional("clipStart", clip.ClipStartSeconds), Optional("clipEnd", clip.ClipEndSeconds),
                       Optional("rate", clip.Rate), Optional("blendIn", clip.BlendIn), Optional("blendOut", clip.BlendOut),
                       Optional("loop", clip.bLoop));
            }

            void Read(TimelineVideoClip& clip) const
            {
                Object(Required("start", clip.Start), Required("end", clip.End), Required("video", clip.Video),
                       Optional("volume", clip.Volume), Optional("fadeIn", clip.FadeIn), Optional("fadeOut", clip.FadeOut));
            }

            void Read(TimelineAudioCue& cue) const
            {
                Object(Required("t", cue.Tick), Required("clip", cue.Clip), Optional("volume", cue.Volume),
                       Optional("onSkip", cue.OnSkip));
            }

            void Read(TimelineSubtitleCue& cue) const
            {
                Object(Required("t", cue.Tick), Required("duration", cue.Duration), Required("textId", cue.TextId));
            }

            // 写像の名前は入力データなので、欄名の照合はせず、値にだけ型の検査を適用する。
            template <typename T, typename ReadEntry>
            void ReadMap(VariableArray<T>& out, ReadEntry readEntry) const
            {
                if (!IsObject())
                    return;
                out.clear();
                out.reserve(Value.GetObjectSize());
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                    readEntry(Member(i), Value.GetMemberName(i), out.emplace_back());
            }

            void Read(VariableArray<TimelineLabel>& labels) const
            {
                ReadMap(labels, [](const Reader& child, const String& name, TimelineLabel& label)
                {
                    label.Name = name;
                    child.Read(label.Tick);
                });
            }

            void Read(VariableArray<TimelineBranchTarget>& targets) const
            {
                ReadMap(targets, [](const Reader& child, const String& name, TimelineBranchTarget& target)
                {
                    target.Value = name;
                    child.Read(target.Label);
                });
            }

            void Read(VariableArray<TimelineEventArg>& args) const
            {
                ReadMap(args, [](const Reader& child, const String& name, TimelineEventArg& arg)
                {
                    arg.Key = name;
                    switch (child.Value.GetType())
                    {
                    case Core::JsonType::String:
                        arg.Type = TimelineEventArgType::String;
                        child.Read(arg.StringValue);
                        break;
                    case Core::JsonType::Number:
                        arg.Type = TimelineEventArgType::Number;
                        child.Read(arg.NumberValue);
                        break;
                    case Core::JsonType::Boolean:
                        arg.Type = TimelineEventArgType::Bool;
                        child.Read(arg.bBoolValue);
                        break;
                    default:
                        child.Error(TEXT("イベントの引数には文字列、数、真偽値のいずれかが必要です"));
                        break;
                    }
                });
            }

            void Read(TimelineEvent& event) const
            {
                // スキップ時の状態進行がずれないよう、イベントでは onSkip の指定を必須にする。
                Object(Required("t", event.Tick), Required("name", event.Name), Optional("args", event.Args),
                       Required("onSkip", event.OnSkip));
            }

            void Read(TimelineControlOp& op) const
            {
                Object(Required("t", op.Tick), Required("op", op.Op), Optional("key", op.Key),
                       Optional("targets", op.Targets), Optional("default", op.DefaultLabel), Optional("target", op.Label));
            }

            void Read(TimelineLifecycleKey& key) const
            {
                Object(Required("t", key.Tick), Required("action", key.Action), Required("actor", key.Actor));
            }

            void ReadTrack(VariableArray<TimelineTrack>& tracks, size_t inputIndex)
            {
                String kindName;
                size_t kindIndex;
                if (!ReadSelector("kind", kindName, kindIndex))
                    return;
                TimelineTrackKind kind;
                if (!TryParseTimelineJsonName(kindName, kind))
                {
                    Member(kindIndex).Warning(TEXT("知らないトラック種別 \"") + kindName + TEXT("\" を捨てた"));
                    return;
                }

                auto& track = tracks.emplace_back();
                InputTrackIndices.push_back(inputIndex);
                track.Kind = kind;
                bEnvTrack = kind == TimelineTrackKind::Env;
                auto fields = [&](auto... specific)
                {
                    ReadMembers("kind", Required("name", track.Name), specific...);
                };
                switch (kind)
                {
                case TimelineTrackKind::Camera:
                    fields(Required("shots", track.Camera.Shots));
                    break;
                case TimelineTrackKind::Transform:
                    fields(Required("actor", track.Transform.Actor), Optional("space", track.Transform.Space),
                           Optional("position", track.Transform.Position), Optional("rotation", track.Transform.Rotation));
                    break;
                case TimelineTrackKind::Visibility:
                    fields(Required("actor", track.Visibility.Actor), Optional("keys", track.Visibility.Keys));
                    break;
                case TimelineTrackKind::Animation:
                    fields(Required("actor", track.Animation.Actor), Required("clips", track.Animation.Clips));
                    break;
                case TimelineTrackKind::Env:
                    fields(Optional("sunAltitude", track.Env.SunAltitudeDegrees), Optional("sunAzimuth", track.Env.SunAzimuthDegrees),
                           Optional("fog", track.Env.Fog), Optional("timeOfDay", track.Env.TimeOfDayHours),
                           Optional("rain", track.Env.RainIntensity), Optional("cloudCover", track.Env.CloudCover));
                    break;
                case TimelineTrackKind::Post:
                    fields(Optional("exposureCompensation", track.Post.ExposureCompensation), Optional("profile", track.Post.Profile));
                    break;
                case TimelineTrackKind::Audio:
                    fields(Required("cues", track.Audio.Cues));
                    break;
                case TimelineTrackKind::Subtitle:
                    fields(Required("cues", track.Subtitle.Cues));
                    break;
                case TimelineTrackKind::Event:
                    fields(Required("events", track.Event.Events));
                    break;
                case TimelineTrackKind::Control:
                    fields(Optional("labels", track.Control.Labels), Required("ops", track.Control.Ops));
                    break;
                case TimelineTrackKind::Lifecycle:
                    fields(Required("keys", track.Lifecycle.Keys));
                    break;
                case TimelineTrackKind::VideoClip:
                    fields(Required("clips", track.Video.Clips));
                    break;
                }
            }

            void Read(VariableArray<TimelineTrack>& tracks) const
            {
                if (!IsArray())
                    return;
                tracks.clear();
                InputTrackIndices.clear();
                for (size_t i = 0; i < Value.GetArraySize(); ++i)
                    Element(i).ReadTrack(tracks, i);
            }

            void Read(Timeline& timeline) const
            {
                TimelineTick version;
                size_t versionIndex;
                if (!ReadSelector("formatVersion", version, versionIndex))
                    return;
                if (version != TimelineFormatVersion)
                {
                    Member(versionIndex).Error(TEXT("対応する形式の版は 1 です"));
                    return;
                }
                TickRate rate;
                ReadMembers("formatVersion", Required("id", timeline.Id), Required("ticksPerSecond", rate),
                            Required("frameRate", timeline.FrameRate), Required("duration", timeline.Duration),
                            Required("seed", timeline.Seed), Required("requires", timeline.Requires),
                            Required("actors", timeline.Actors), Required("tracks", timeline.Tracks), Required("labels", timeline.Labels));
                for (auto& track : timeline.Tracks)
                {
                    if (track.Kind != TimelineTrackKind::Animation)
                        continue;
                    for (auto& clip : track.Animation.Clips)
                    {
                        if (clip.End == OmittedClipEnd)
                            clip.End = DeriveTimelineAnimationClipEnd(clip, timeline.Duration);
                    }
                }
            }
        };

        template <typename Buffer, typename Input, typename Parse>
        bool ReadInput(const Input& input, Parse parse, Timeline& timeline, TimelineDiagnostics& diagnostics)
        {
            diagnostics.Clear();
            JsonDocument document;
            auto parseBuffer = [&](const auto& buffer)
            {
                String error;
                if (parse(buffer, document, &error))
                    return true;
                diagnostics.AddError({}, TEXT("JSON の構文が正しくありません"));
                diagnostics.Entries.back().Line = ParseErrorLine(buffer, error);
                return false;
            };
            bool parsed = parseBuffer(input);
            if (parsed)
            {
                Buffer marked;
                MarkRoundedIntegers(input, marked);
                if (!marked.empty())
                    parsed = parseBuffer(marked);
            }

            timeline = Timeline{};
            if (!parsed)
                return false;
            const auto root = document.GetRoot();
            TimelineJsonLineMap lines;
            lines.Build(root, input);
            VariableArray<size_t> inputTrackIndices;
            Reader{root, {}, diagnostics, inputTrackIndices, lines, lines.GetRoot()}.Read(timeline);
            if (!diagnostics.HasErrors())
            {
                const size_t firstLint = diagnostics.Entries.size();
                (void)LintTimeline(timeline, diagnostics);
                for (size_t i = firstLint; i < diagnostics.Entries.size(); ++i)
                {
                    auto& entry = diagnostics.Entries[i];
                    RestoreInputTrackIndex(entry.Path, inputTrackIndices);
                    entry.Line = lines.FindLine(root, entry.Path);
                }
            }
            if (diagnostics.HasErrors())
            {
                timeline = Timeline{};
                return false;
            }
            return true;
        }
    }

    bool ReadTimelineJson(const Container::String& text, Timeline& outTimeline, TimelineDiagnostics& outDiagnostics)
    {
        return ReadInput<String>(text, JsonDocument::TryParse, outTimeline, outDiagnostics);
    }

    bool ReadTimelineJsonUtf8(Container::Span<const uint8_t> bytes, Timeline& outTimeline, TimelineDiagnostics& outDiagnostics)
    {
        if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
            bytes = bytes.subspan(3);
        return ReadInput<VariableArray<uint8_t>>(bytes, JsonDocument::TryParseUtf8, outTimeline, outDiagnostics);
    }
}

// メモリ上のタイムラインの値、時刻、参照を検査し、JSON パス付きの診断を追記する。
#include "Cinematic/TimelineJson.h"
#include "Math/QuaternionUtils.h"
#include "Text/Utf8.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <type_traits>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        using Container::Set;
        using Container::String;
        using Container::VariableArray;

        String IndexedPath(const String& arrayPath, size_t index)
        {
            char suffix[32];
            std::snprintf(suffix, sizeof(suffix), "[%zu]", index);
            return arrayPath + suffix;
        }

        bool IsWhitespace(uint32_t scalar)
        {
            // Unicode の White_Space。全角空白も論理 ID の両端には置けない。
            return (scalar >= 0x09 && scalar <= 0x0D) || scalar == 0x20 || scalar == 0x85 ||
                   scalar == 0xA0 || scalar == 0x1680 || (scalar >= 0x2000 && scalar <= 0x200A) ||
                   scalar == 0x2028 || scalar == 0x2029 || scalar == 0x202F || scalar == 0x205F || scalar == 0x3000;
        }

        bool IsLogicalId(const String& id)
        {
            if (id.empty() || id.front() == '/' || id.find('\\') != String::npos || id.find(':') != String::npos)
                return false;

            const Container::Span<const char> bytes(id.data(), id.size());
            size_t last = id.size() - 1;
            while (last > 0 && (static_cast<uint8_t>(id[last]) & 0xC0) == 0x80)
                --last;
            if (IsWhitespace(Core::DecodeUtf8(bytes, 0).Codepoint) || IsWhitespace(Core::DecodeUtf8(bytes, last).Codepoint))
                return false;

            size_t start = 0;
            while (start < id.size())
            {
                const size_t slash = id.find('/', start);
                const size_t end = slash == String::npos ? id.size() : slash;
                if (end - start == 2 && id[start] == '.' && id[start + 1] == '.')
                    return false;
                if (slash == String::npos)
                    break;
                start = slash + 1;
            }
            return true;
        }

        bool IsTextId(const String& id)
        {
            for (const auto ch : id)
            {
                if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                      ch == '_' || ch == '.' || ch == '-'))
                    return false;
            }
            return !id.empty();
        }

        bool IsInt64String(const String& text)
        {
            const char* end = text.data() + text.size();
            int64_t value;
            const auto [next, error] = std::from_chars(text.data(), end, value);
            return error == std::errc{} && next == end;
        }

        bool SubtitleEndsAfter(const TimelineSubtitleCue& cue, TimelineTick limit)
        {
            // 終端が tick の表現範囲外でも、加算する前に比較結果が決まる。
            if (cue.Duration > 0 && cue.Tick > INT64_MAX - cue.Duration)
                return true;
            if (cue.Duration < 0 && cue.Tick < INT64_MIN - cue.Duration)
                return false;
            return cue.Tick + cue.Duration > limit;
        }

        struct TimelineLinter
        {
            const Timeline& Data;
            TimelineDiagnostics& Diagnostics;
            struct LabelReference
            {
                TimelineTick Tick = 0;
                bool Resolved = false;
                bool LandingVisited = false;
            };
            Container::Map<String, LabelReference> ReferencedLabels;
            Set<String> ReachableLabels;
            Set<String> TransformActors;
            Set<String> VisibilityActors;
            bool HasCamera = false;
            bool HasVideo = false;

            void CheckTickRange(TimelineTick tick, const String& path) const
            {
                if (!IsTimelineTickInRange(tick))
                    Diagnostics.AddError(path, TEXT("時刻と長さは絶対値 2^53 以下の整数で指定してください"));
            }

            void CheckDuration(bool exceedsDuration, const String& path, bool& alreadyWarned) const
            {
                if (exceedsDuration && !alreadyWarned)
                {
                    Diagnostics.AddWarning(path, TEXT("タイムラインの終了時刻を超えています"));
                    alreadyWarned = true;
                }
            }

            void CheckActor(const String& name, const String& path) const
            {
                if (name.empty() || Data.FindActorIndex(name) < 0)
                    Diagnostics.AddError(path, TEXT("定義済みのアクター名を指定してください"));
            }

            void CheckLabelReference(const String& name, const String& path)
            {
                auto [entry, inserted] = ReferencedLabels.try_emplace(name);
                auto& reference = entry->second;
                if (inserted && !name.empty())
                    reference.Resolved = Data.TryFindLabelTick(name, reference.Tick);
                if (!reference.Resolved)
                    Diagnostics.AddError(path, TEXT("定義済みのラベル名を指定してください"));
            }

            void CheckAsset(const String& id, const String& path) const
            {
                if (!IsLogicalId(id))
                    Diagnostics.AddError(path, TEXT("アセットの論理 ID を指定してください"));
            }

            void CheckRequires(const VariableArray<String>& ids, const String& path) const
            {
                for (size_t i = 0; i < ids.size(); ++i)
                    CheckAsset(ids[i], IndexedPath(path, i));
            }

            void CheckActors() const
            {
                Set<String> names;
                for (size_t i = 0; i < Data.Actors.size(); ++i)
                {
                    const auto& actor = Data.Actors[i];
                    const String path = IndexedPath("actors", i);
                    if (actor.Name.empty())
                        Diagnostics.AddError(path + ".name", TEXT("アクター名が空です"));
                    if (!names.insert(actor.Name).second)
                        Diagnostics.AddError(path + ".name", TEXT("アクター名が重複しています"));
                    if (actor.Source == TimelineActorSource::Spawn || !actor.Asset.empty())
                        CheckAsset(actor.Asset, path + ".asset");
                }
            }

            void MarkReachableLabels()
            {
                VariableArray<const TimelineLabel*> labels;
                for (const auto& label : Data.Labels)
                    labels.push_back(&label);
                VariableArray<const TimelineControlOp*> ops;
                for (const auto& track : Data.Tracks)
                {
                    if (track.Kind == TimelineTrackKind::Control)
                    {
                        for (const auto& label : track.Control.Labels)
                            labels.push_back(&label);
                        for (const auto& op : track.Control.Ops)
                            ops.push_back(&op);
                    }
                }
                // 同じ tick では、収集時のトラック順とトラック内の op 順を保つ。
                std::stable_sort(ops.begin(), ops.end(), [](const auto* lhs, const auto* rhs)
                {
                    return lhs->Tick < rhs->Tick;
                });
                const auto firstOpAtOrAfter = [&](TimelineTick tick) -> size_t
                {
                    const auto first = std::lower_bound(ops.begin(), ops.end(), tick,
                        [](const auto* op, TimelineTick start) { return op->Tick < start; });
                    return static_cast<size_t>(first - ops.begin());
                };

                VariableArray<uint8_t> visited(ops.size(), 0);
                VariableArray<size_t> pending;
                const auto followPlayback = [&](TimelineTick start, size_t index)
                {
                    const bool hasNextOp = index < ops.size() && ops[index]->Tick <= Data.Duration;
                    const TimelineTick end = hasNextOp ? ops[index]->Tick : Data.Duration;
                    for (const auto* label : labels)
                    {
                        if (start <= label->Tick && label->Tick <= end)
                            ReachableLabels.insert(label->Name);
                    }
                    if (hasNextOp && !visited[index])
                    {
                        visited[index] = 1;
                        pending.push_back(index);
                    }
                };
                const auto followLabel = [&](const String& name)
                {
                    const auto it = ReferencedLabels.find(name);
                    if (it != ReferencedLabels.end() && it->second.Resolved && !it->second.LandingVisited)
                    {
                        it->second.LandingVisited = true;
                        const TimelineTick start = it->second.Tick;
                        followPlayback(start, firstOpAtOrAfter(start));
                    }
                };

                followPlayback(0, firstOpAtOrAfter(0));
                while (!pending.empty())
                {
                    const size_t index = pending.back();
                    pending.pop_back();
                    const auto& op = *ops[index];
                    if (op.Op == TimelineControlOpKind::Jump)
                    {
                        followLabel(op.Label);
                        continue;
                    }
                    for (const auto& target : op.Targets)
                        followLabel(target.Label);
                    if (op.DefaultLabel.empty())
                        followPlayback(op.Tick, index + 1);
                    else
                        followLabel(op.DefaultLabel);
                }
            }

            void CheckLabels(const VariableArray<TimelineLabel>& labels, const String& labelsPath, Set<String>& names) const
            {
                bool warned = false;
                for (const auto& label : labels)
                {
                    const String path = labelsPath + "." + label.Name;
                    if (label.Name.empty())
                        Diagnostics.AddError(path, TEXT("ラベル名が空です"));
                    if (!names.insert(label.Name).second)
                        Diagnostics.AddError(path, TEXT("ラベル名が重複しています"));
                    CheckTickRange(label.Tick, path);
                    if (label.Tick < 0)
                        Diagnostics.AddError(path, TEXT("ラベルの時刻が負です"));
                    CheckDuration(label.Tick > Data.Duration, path, warned);
                    if (ReachableLabels.contains(label.Name))
                        continue;
                    const auto it = ReferencedLabels.find(label.Name);
                    if (it == ReferencedLabels.end() || !it->second.Resolved)
                        Diagnostics.AddWarning(path, TEXT("このラベルを参照する分岐やジャンプがなく、再生でも通りません"));
                    else
                        Diagnostics.AddWarning(path, TEXT("到達できる分岐やジャンプから飛ばれず、再生でも通りません"));
                }
            }

            // チャンネルのキーだけが同一 tick を禁止する。他の点イベントは配列順に処理できる。
            template <typename T, typename Inspect>
            void CheckTimedItems(const VariableArray<T>& items, const String& path, bool strictlyIncreasing,
                                 Inspect inspect) const
            {
                bool warned = false;
                for (size_t i = 0; i < items.size(); ++i)
                {
                    const auto& item = items[i];
                    const String itemPath = IndexedPath(path, i);
                    const String tickPath = itemPath + ".t";
                    CheckTickRange(item.Tick, tickPath);
                    if (item.Tick < 0)
                        Diagnostics.AddError(tickPath, TEXT("時刻が負です"));
                    if (i > 0 && item.Tick < items[i - 1].Tick)
                        Diagnostics.AddError(tickPath, TEXT("時刻が直前の要素より前です"));
                    if (strictlyIncreasing && i > 0 && item.Tick == items[i - 1].Tick)
                        Diagnostics.AddError(tickPath, TEXT("キーの時刻が重複しています"));
                    if constexpr (std::is_same_v<T, TimelineSubtitleCue>)
                        CheckDuration(SubtitleEndsAfter(item, Data.Duration), itemPath + ".duration", warned);
                    else
                        CheckDuration(item.Tick > Data.Duration, tickPath, warned);
                    inspect(item, itemPath);
                }
            }

            template <typename T, typename Inspect>
            void CheckRanges(const VariableArray<T>& ranges, const String& path, Inspect inspect) const
            {
                bool warned = false;
                for (size_t i = 0; i < ranges.size(); ++i)
                {
                    const auto& range = ranges[i];
                    const String itemPath = IndexedPath(path, i);
                    CheckTickRange(range.Start, itemPath + ".start");
                    CheckTickRange(range.End, itemPath + ".end");
                    if (range.Start < 0)
                        Diagnostics.AddError(itemPath + ".start", TEXT("開始時刻が負です"));
                    if (i > 0 && range.Start < ranges[i - 1].Start)
                        Diagnostics.AddError(itemPath + ".start", TEXT("開始時刻が直前の要素より前です"));
                    if (range.End < range.Start)
                        Diagnostics.AddError(itemPath + ".end", TEXT("終了時刻が開始時刻より前です"));
                    CheckDuration(range.End > Data.Duration, itemPath + ".end", warned);
                    inspect(range, itemPath);
                }
            }

            void CheckFinite(double value, const String& path) const
            {
                if (!std::isfinite(value))
                    Diagnostics.AddError(path, TEXT("有限の数を指定してください"));
            }

            void CheckHandle(const TimelineBezierHandle& handle, const String& path) const
            {
                if (!std::isfinite(handle.X) || handle.X < 0 || handle.X > 1)
                    Diagnostics.AddError(path + "[0]", TEXT("制御点の X は 0 以上 1 以下の有限の数で指定してください"));
                CheckFinite(handle.Y, path + "[1]");
            }

            template <typename T>
            void CheckChannel(const TimelineChannel<T>& channel, const String& path) const
            {
                CheckTimedItems(channel.Keys, path, true, [&](const TimelineKey<T>& key, const String& keyPath)
                {
                    if constexpr (std::is_same_v<T, float>)
                        CheckFinite(key.Value, keyPath + ".v");
                    if constexpr (std::is_same_v<T, Math::Vector3> || std::is_same_v<T, Math::Quaternion>)
                    {
                        CheckFinite(key.Value.x, keyPath + ".v[0]");
                        CheckFinite(key.Value.y, keyPath + ".v[1]");
                        CheckFinite(key.Value.z, keyPath + ".v[2]");
                    }
                    if constexpr (std::is_same_v<T, Math::Quaternion>)
                    {
                        CheckFinite(key.Value.w, keyPath + ".v[3]");
                        if (key.Value.x == 0 && key.Value.y == 0 && key.Value.z == 0 && key.Value.w == 0)
                            Diagnostics.AddError(keyPath + ".v", TEXT("四元数の長さが 0 です"));
                        else if (std::abs(Math::QuaternionUtils::Length(key.Value) - 1.0f) > 1e-3f)
                            Diagnostics.AddWarning(keyPath + ".v", TEXT("四元数の長さが 1 ではありません。正規化して使います"));
                        if (key.Interp == TimelineInterp::CatmullRom)
                            Diagnostics.AddWarning(keyPath + ".interp", TEXT("四元数の CatmullRom は線形の Slerp として扱います"));
                    }
                    CheckHandle(key.TangentIn, keyPath + ".tin");
                    CheckHandle(key.TangentOut, keyPath + ".tout");
                });
            }

            enum class EnvRange { Unrestricted, TimeOfDay, UnitInterval };

            // affectsSky は、値が変わると空の LUT を作り直すかどうかを示す。
            void CheckEnvChannel(const TimelineFloatChannel& channel, const String& path, bool affectsSky,
                                 EnvRange range = EnvRange::Unrestricted) const
            {
                CheckChannel(channel, path);
                for (size_t i = 0; i < channel.Keys.size(); ++i)
                {
                    const auto& key = channel.Keys[i];
                    if (range == EnvRange::TimeOfDay && (key.Value < 0 || key.Value >= 24))
                        Diagnostics.AddError(IndexedPath(path, i) + ".v", TEXT("時刻は 0 時以上 24 時未満で指定してください"));
                    if (range == EnvRange::UnitInterval && (key.Value < 0 || key.Value > 1))
                        Diagnostics.AddError(IndexedPath(path, i) + ".v", TEXT("値は 0 以上 1 以下で指定してください"));

                    if (affectsSky && key.Interp != TimelineInterp::Step && i + 1 < channel.Keys.size() &&
                        key.Value != channel.Keys[i + 1].Value)
                    {
                        Diagnostics.AddWarning(IndexedPath(path, i) + ".interp",
                            TEXT("空の LUT を作り直すとフレームが引っかかります。カットや暗転に合わせて段階的に（step）変えてください"));
                    }
                }
            }

            void CheckHandheld(const HandheldSettings& handheld, const String& path) const
            {
                const auto amplitude = [&](float value, const String& field)
                {
                    if (!std::isfinite(value) || value < 0)
                        Diagnostics.AddError(field, TEXT("振幅は 0 以上の有限の数で指定してください"));
                };
                amplitude(handheld.PitchAmplitudeDegrees, path + ".pitchAmplitudeDegrees");
                amplitude(handheld.YawAmplitudeDegrees, path + ".yawAmplitudeDegrees");
                amplitude(handheld.RollAmplitudeDegrees, path + ".rollAmplitudeDegrees");
                for (size_t i = 0; i < 3; ++i)
                    amplitude(handheld.PositionAmplitudeMeters[i], IndexedPath(path + ".positionAmplitudeMeters", i));
                CheckFinite(handheld.FrequencyHz, path + ".frequencyHz");
                CheckFinite(handheld.Lacunarity, path + ".lacunarity");
                CheckFinite(handheld.Gain, path + ".gain");
            }

            void CheckShot(const TimelineCameraShot& shot, const String& path) const
            {
                if (shot.Position.IsEmpty())
                    Diagnostics.AddError(path + ".position", TEXT("ショットには位置のキーが必要です"));
                if (shot.Rotation.IsEmpty() && !shot.LookAt.bEnabled)
                    Diagnostics.AddError(path + ".rotation", TEXT("回転のキーまたは注視先のアクターが必要です"));
                if (shot.LookAt.bEnabled)
                    CheckActor(shot.LookAt.Actor, path + ".lookAt.actor");
                if (shot.Focus.Mode == TimelineFocusMode::Actor)
                    CheckActor(shot.Focus.Actor, path + ".focus.actor");
                if (shot.Focus.Mode == TimelineFocusMode::Keys && shot.Focus.Distance.IsEmpty())
                    Diagnostics.AddError(path + ".focus.distance", TEXT("ピントを合わせる距離のキーが必要です"));
                CheckTickRange(shot.BlendIn.Duration, path + ".blendIn.duration");
                if (shot.BlendIn.Duration < 0)
                    Diagnostics.AddError(path + ".blendIn.duration", TEXT("ブレンド時間が負です"));
                CheckHandheld(shot.Handheld, path + ".handheld");
                if (!std::isfinite(shot.LetterboxAspect) || shot.LetterboxAspect <= 0)
                    Diagnostics.AddError(path + ".letterboxAspect", TEXT("縦横比は正の有限の数で指定してください"));
                for (size_t i = 0; i < 3; ++i)
                    CheckFinite(shot.FadeColor[i], IndexedPath(path + ".fadeColor", i));
                CheckChannel(shot.Position, path + ".position");
                CheckChannel(shot.Rotation, path + ".rotation");
                CheckChannel(shot.FocalLengthMm, path + ".focalLengthMm");
                CheckChannel(shot.Aperture, path + ".aperture");
                CheckChannel(shot.ExposureEV100, path + ".exposureEV100");
                CheckChannel(shot.Focus.Distance, path + ".focus.distance");
                CheckChannel(shot.Letterbox, path + ".letterbox");
                CheckChannel(shot.Fade, path + ".fade");
            }

            void CheckClip(const TimelineAnimationClip& clip, const String& path) const
            {
                CheckAsset(clip.Clip, path + ".clip");
                if (!std::isfinite(clip.Rate) || clip.Rate <= 0)
                    Diagnostics.AddError(path + ".rate", TEXT("再生速度は正の有限の数で指定してください"));
                CheckTickRange(clip.BlendIn, path + ".blendIn");
                CheckTickRange(clip.BlendOut, path + ".blendOut");
                if (clip.BlendIn < 0)
                    Diagnostics.AddError(path + ".blendIn", TEXT("ブレンドイン時間が負です"));
                if (clip.BlendOut < 0)
                    Diagnostics.AddError(path + ".blendOut", TEXT("ブレンドアウト時間が負です"));
                CheckFinite(clip.ClipStartSeconds, path + ".clipStart");
                CheckFinite(clip.ClipEndSeconds, path + ".clipEnd");
                if (clip.ClipEndSeconds != 0 && clip.ClipEndSeconds < clip.ClipStartSeconds)
                    Diagnostics.AddError(path + ".clipEnd", TEXT("クリップ内の終了時刻が開始時刻より前です"));
            }

            void CheckVolume(float volume, const String& path) const
            {
                if (!std::isfinite(volume) || volume < 0)
                    Diagnostics.AddError(path, TEXT("音量は 0 以上の有限の数で指定してください"));
            }

            void CheckVideoTrack(const TimelineVideoTrack& track, const String& path) const
            {
                const TimelineVideoClip* previous = nullptr;
                CheckRanges(track.Clips, path + ".clips", [&](const TimelineVideoClip& clip, const String& clipPath)
                {
                    if (previous && clip.Start < previous->End)
                        Diagnostics.AddError(clipPath + ".start", TEXT("直前の動画が終わる前に次の動画が始まります"));
                    previous = &clip;
                    if (clip.End == clip.Start)
                        Diagnostics.AddError(clipPath + ".end", TEXT("動画の終了時刻は開始時刻より後に指定してください"));
                    CheckAsset(clip.Video, clipPath + ".video");
                    CheckVolume(clip.Volume, clipPath + ".volume");
                    CheckTickRange(clip.FadeIn, clipPath + ".fadeIn");
                    CheckTickRange(clip.FadeOut, clipPath + ".fadeOut");
                    if (clip.FadeIn < 0)
                        Diagnostics.AddError(clipPath + ".fadeIn", TEXT("フェードイン時間が負です"));
                    if (clip.FadeOut < 0)
                        Diagnostics.AddError(clipPath + ".fadeOut", TEXT("フェードアウト時間が負です"));
                });
            }

            void CheckEvent(const TimelineEvent& event, const String& path) const
            {
                if (event.Name.empty())
                    Diagnostics.AddError(path + ".name", TEXT("イベント名が空です"));
                const bool isStateSet = event.Name == TimelineStateSetEventName;
                Set<String> keys;
                for (const auto& arg : event.Args)
                {
                    const String argPath = path + ".args." + arg.Key;
                    if (arg.Key.empty())
                        Diagnostics.AddError(argPath, TEXT("引数名が空です"));
                    if (!keys.insert(arg.Key).second)
                        Diagnostics.AddError(argPath, TEXT("引数名が重複しています"));
                    if (arg.Type == TimelineEventArgType::Number)
                        CheckFinite(arg.NumberValue, argPath);
                    if (!isStateSet)
                        continue;
                    if (arg.Key == TimelineStateSetKeyArg &&
                        (arg.Type != TimelineEventArgType::String || arg.StringValue.empty()))
                        Diagnostics.AddError(argPath, TEXT("状態のキーには空でない文字列を指定してください"));
                    if (arg.Key == TimelineStateSetValueArg &&
                        arg.Type == TimelineEventArgType::String && !IsInt64String(arg.StringValue))
                        Diagnostics.AddError(argPath, TEXT("状態の値には真偽値、数、または符号付き 64 ビット整数を表す文字列を指定してください"));
                }
                if (isStateSet)
                {
                    if (!keys.contains(TimelineStateSetKeyArg))
                        Diagnostics.AddError(path + ".args." + TimelineStateSetKeyArg, TEXT("状態のキーが必要です"));
                    if (!keys.contains(TimelineStateSetValueArg))
                        Diagnostics.AddError(path + ".args." + TimelineStateSetValueArg, TEXT("状態の値が必要です"));
                    if (event.OnSkip != TimelineOnSkip::Run)
                        Diagnostics.AddWarning(path + ".onSkip",
                            TEXT("スキップすると状態が更新されず、通常の再生と結果がずれます。run を指定してください"));
                }
            }

            void CheckOp(const TimelineControlOp& op, const String& path)
            {
                if (op.Op == TimelineControlOpKind::Jump)
                {
                    CheckLabelReference(op.Label, path + ".target");
                    return;
                }
                if (op.Key.empty())
                    Diagnostics.AddError(path + ".key", TEXT("分岐に使う状態キーが空です"));
                if (op.Targets.empty())
                    Diagnostics.AddError(path + ".targets", TEXT("分岐先が一つもありません"));
                Set<String> values;
                for (const auto& target : op.Targets)
                {
                    const String targetPath = path + ".targets." + target.Value;
                    if (!values.insert(target.Value).second)
                        Diagnostics.AddError(targetPath, TEXT("分岐の値が重複しています"));
                    CheckLabelReference(target.Label, targetPath);
                }
                if (!op.DefaultLabel.empty())
                    CheckLabelReference(op.DefaultLabel, path + ".default");
            }

            void CheckTrack(const TimelineTrack& track, const String& path)
            {
                switch (track.Kind)
                {
                case TimelineTrackKind::Camera:
                    if (HasCamera)
                        Diagnostics.AddWarning(path + ".kind", TEXT("カメラトラックが複数あります。有効なショットを持つ最初のトラックを使います"));
                    HasCamera = true;
                    CheckRanges(track.Camera.Shots, path + ".shots", [&](const auto& shot, const String& shotPath)
                    {
                        CheckShot(shot, shotPath);
                    });
                    break;
                case TimelineTrackKind::Transform:
                    CheckActor(track.Transform.Actor, path + ".actor");
                    if (!TransformActors.insert(track.Transform.Actor).second)
                        Diagnostics.AddWarning(path + ".actor", TEXT("同じアクターの変換トラックが複数あります。後のトラックを使います"));
                    CheckChannel(track.Transform.Position, path + ".position");
                    CheckChannel(track.Transform.Rotation, path + ".rotation");
                    break;
                case TimelineTrackKind::Visibility:
                    CheckActor(track.Visibility.Actor, path + ".actor");
                    if (!VisibilityActors.insert(track.Visibility.Actor).second)
                        Diagnostics.AddWarning(path + ".actor", TEXT("同じアクターの表示トラックが複数あります。後のトラックを使います"));
                    CheckChannel(track.Visibility.Keys, path + ".keys");
                    break;
                case TimelineTrackKind::Animation:
                    CheckActor(track.Animation.Actor, path + ".actor");
                    CheckRanges(track.Animation.Clips, path + ".clips", [&](const auto& clip, const String& clipPath)
                    {
                        CheckClip(clip, clipPath);
                    });
                    break;
                case TimelineTrackKind::Env:
                    CheckEnvChannel(track.Env.SunAltitudeDegrees, path + ".sunAltitude", true);
                    CheckEnvChannel(track.Env.SunAzimuthDegrees, path + ".sunAzimuth", true);
                    // 霧を連続的に変えても空の LUT は作り直さないので、警告しない。
                    CheckChannel(track.Env.Fog, path + ".fog");
                    CheckEnvChannel(track.Env.TimeOfDayHours, path + ".timeOfDay", true, EnvRange::TimeOfDay);
                    // 雨量を連続的に変えても空の LUT は作り直さないので、警告は出さず、値の範囲は確認する。
                    CheckEnvChannel(track.Env.RainIntensity, path + ".rain", false, EnvRange::UnitInterval);
                    CheckEnvChannel(track.Env.CloudCover, path + ".cloudCover", true, EnvRange::UnitInterval);
                    break;
                case TimelineTrackKind::Post:
                    if (!track.Post.Profile.empty())
                        CheckAsset(track.Post.Profile, path + ".profile");
                    CheckChannel(track.Post.ExposureCompensation, path + ".exposureCompensation");
                    break;
                case TimelineTrackKind::Audio:
                    CheckTimedItems(track.Audio.Cues, path + ".cues", false, [&](const auto& cue, const String& cuePath)
                    {
                        CheckAsset(cue.Clip, cuePath + ".clip");
                        CheckVolume(cue.Volume, cuePath + ".volume");
                    });
                    break;
                case TimelineTrackKind::Subtitle:
                    CheckTimedItems(track.Subtitle.Cues, path + ".cues", false, [&](const auto& cue, const String& cuePath)
                    {
                        CheckTickRange(cue.Duration, cuePath + ".duration");
                        if (cue.Duration <= 0)
                            Diagnostics.AddError(cuePath + ".duration", TEXT("字幕の表示時間は正の値で指定してください"));
                        if (!IsTextId(cue.TextId))
                            Diagnostics.AddError(cuePath + ".textId", TEXT("字幕のキーには半角英数字、下線、ピリオド、ハイフンを 1 文字以上指定してください"));
                    });
                    break;
                case TimelineTrackKind::Event:
                    CheckTimedItems(track.Event.Events, path + ".events", false, [&](const auto& event, const String& eventPath)
                    {
                        CheckEvent(event, eventPath);
                    });
                    break;
                case TimelineTrackKind::Control:
                    CheckTimedItems(track.Control.Ops, path + ".ops", false, [&](const auto& op, const String& opPath)
                    {
                        CheckOp(op, opPath);
                    });
                    break;
                case TimelineTrackKind::Lifecycle:
                    CheckTimedItems(track.Lifecycle.Keys, path + ".keys", false, [&](const auto& key, const String& keyPath)
                    {
                        CheckActor(key.Actor, keyPath + ".actor");
                    });
                    break;
                case TimelineTrackKind::VideoClip:
                    if (HasVideo)
                        Diagnostics.AddError(path + ".kind", TEXT("動画トラックは 1 本だけ指定できます"));
                    HasVideo = true;
                    CheckVideoTrack(track.Video, path);
                    break;
                }
            }

            void Run()
            {
                if (Data.Id.empty())
                    Diagnostics.AddError("id", TEXT("タイムラインの ID が空です"));
                CheckTickRange(Data.Duration, "duration");
                if (Data.Duration < 0)
                    Diagnostics.AddError("duration", TEXT("タイムラインの長さが負です"));
                if (Data.FrameRate == 0 || TimelineTicksPerSecond % Data.FrameRate != 0)
                    Diagnostics.AddError("frameRate", TEXT("フレームレートは 48000 を割り切る正の整数で指定してください"));

                CheckRequires(Data.Requires.Models, "requires.models");
                CheckRequires(Data.Requires.Clips, "requires.clips");
                CheckRequires(Data.Requires.Audio, "requires.audio");
                CheckRequires(Data.Requires.Videos, "requires.videos");
                CheckActors();
                for (size_t i = 0; i < Data.Tracks.size(); ++i)
                    CheckTrack(Data.Tracks[i], IndexedPath("tracks", i));
                MarkReachableLabels();
                Set<String> labelNames;
                CheckLabels(Data.Labels, "labels", labelNames);
                for (size_t i = 0; i < Data.Tracks.size(); ++i)
                {
                    const auto& track = Data.Tracks[i];
                    if (track.Kind == TimelineTrackKind::Control)
                        CheckLabels(track.Control.Labels, IndexedPath("tracks", i) + ".labels", labelNames);
                }
            }
        };
    }

    bool LintTimeline(const Timeline& timeline, TimelineDiagnostics& inOutDiagnostics)
    {
        const size_t previousErrors = inOutDiagnostics.CountErrors();
        TimelineLinter{timeline, inOutDiagnostics}.Run();
        return inOutDiagnostics.CountErrors() == previousErrors;
    }
}

// 版 1 の環境音定義を検査し、環境入力を層の重みとピッチに変換する。
#include "Audio/AmbienceDefinition.h"

#include "Audio/AudioMixer.h"
#include "Text/IdentityPool.h"
#include "Text/JsonDocument.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Audio
{
    namespace
    {
        struct InputField
        {
            const char* Name;
            float AudioEnvironmentSample::*Member;
        };

        constexpr InputField InputFields[] = {
            {"rain", &AudioEnvironmentSample::Rain},
            {"wind_speed", &AudioEnvironmentSample::WindSpeed},
            {"wind_gust", &AudioEnvironmentSample::WindGust},
            {"fog", &AudioEnvironmentSample::Fog},
            {"time_of_day_hours", &AudioEnvironmentSample::TimeOfDayHours},
            {"indoor", &AudioEnvironmentSample::Indoor},
            {"canopy_density", &AudioEnvironmentSample::CanopyDensity},
            {"grass_density", &AudioEnvironmentSample::GrassDensity},
            {"wetness", &AudioEnvironmentSample::Wetness},
            {"cloud_cover", &AudioEnvironmentSample::CloudCover},
        };
        static_assert(sizeof(InputFields) / sizeof(InputFields[0]) == kAudioEnvironmentInputCount);

        float ClampFinite(float value, float minValue, float maxValue)
        {
            return std::isfinite(value) ? std::clamp(value, minValue, maxValue) : 0.0f;
        }

        struct InputRange
        {
            float Min;
            float Max;
        };

        // 入力の有効範囲は、この下の SanitizeAudioEnvironmentSample の丸め処理と揃える。
        InputRange GetInputRange(AudioEnvironmentInput input) noexcept
        {
            switch (input)
            {
            case AudioEnvironmentInput::WindSpeed:
                return {0.0f, std::numeric_limits<float>::infinity()};
            case AudioEnvironmentInput::TimeOfDayHours:
                return {0.0f, std::nextafter(24.0f, 0.0f)};
            default:
                return {0.0f, 1.0f};
            }
        }
    } // 無名名前空間

    const char* GetAudioEnvironmentInputName(AudioEnvironmentInput input) noexcept
    {
        const auto index = static_cast<uint32_t>(input);
        return index < kAudioEnvironmentInputCount ? InputFields[index].Name : "";
    }

    bool TryParseAudioEnvironmentInputName(Core::Container::AnsiStringView name, AudioEnvironmentInput& outInput) noexcept
    {
        for (uint32_t i = 0; i < kAudioEnvironmentInputCount; ++i)
        {
            const Core::Container::AnsiStringView candidate(InputFields[i].Name);
            if (name.size() == candidate.size() && name == candidate)
            {
                outInput = static_cast<AudioEnvironmentInput>(i);
                return true;
            }
        }
        return false;
    }

    float GetAudioEnvironmentInputValue(const AudioEnvironmentSample& sample, AudioEnvironmentInput input) noexcept
    {
        const auto index = static_cast<uint32_t>(input);
        return index < kAudioEnvironmentInputCount ? sample.*InputFields[index].Member : 0.0f;
    }

    AudioEnvironmentSample SanitizeAudioEnvironmentSample(const AudioEnvironmentSample& sample) noexcept
    {
        float hours = std::isfinite(sample.TimeOfDayHours) ? std::fmod(sample.TimeOfDayHours, 24.0f) : 0.0f;
        if (hours < 0.0f)
        {
            // 負の微小値を足した結果が丸めで 24 に届く場合も半開区間に収める。
            hours = (std::min)(hours + 24.0f, std::nextafter(24.0f, 0.0f));
        }
        return {
            .Rain = ClampFinite(sample.Rain, 0.0f, 1.0f),
            .WindSpeed = std::isfinite(sample.WindSpeed) ? (std::max)(0.0f, sample.WindSpeed) : 0.0f,
            .WindGust = ClampFinite(sample.WindGust, 0.0f, 1.0f),
            .Fog = ClampFinite(sample.Fog, 0.0f, 1.0f),
            .TimeOfDayHours = hours,
            .Indoor = ClampFinite(sample.Indoor, 0.0f, 1.0f),
            .CanopyDensity = ClampFinite(sample.CanopyDensity, 0.0f, 1.0f),
            .GrassDensity = ClampFinite(sample.GrassDensity, 0.0f, 1.0f),
            .Wetness = ClampFinite(sample.Wetness, 0.0f, 1.0f),
            .CloudCover = ClampFinite(sample.CloudCover, 0.0f, 1.0f),
        };
    }
} // 名前空間 NorvesLib::Modules::Audio

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        using Core::JsonValue;
        using Core::Container::String;
        using Core::Container::VariableArray;
        using Reason = AmbienceRejectReason;

        constexpr double FloatMax = (std::numeric_limits<float>::max)();

        String MemberPath(const String& parent, const String& name)
        {
            return parent.empty() ? name : parent + '.' + name;
        }

        String IndexPath(const String& parent, size_t index)
        {
            char suffix[32];
            std::snprintf(suffix, sizeof(suffix), "[%zu]", index);
            return parent + suffix;
        }

        struct Field
        {
            const char* Name;
            bool bRequired = false;
        };

        class DefinitionReader
        {
        public:
            DefinitionReader(const IAmbienceSoundLookup& lookup, AmbienceReloadReport& report)
                : m_Lookup(lookup), m_Report(report)
            {
            }

            void Read(JsonValue root, AmbienceDefinition& definition)
            {
                constexpr Field fields[] = {{"version", true}, {"layers", true}};
                ReadObject(root, {}, fields, [&](const String& name, JsonValue value, const String& path)
                {
                    if (name == "version")
                    {
                        if (!value.IsNumber() || value.AsNumber() != 1.0)
                        {
                            Reject(Reason::UnsupportedVersion, path, "対応する環境音定義の版は 1 です");
                        }
                    }
                    else if (!value.IsArray())
                    {
                        Reject(Reason::InvalidValue, path, "層の配列が必要です");
                    }
                    else
                    {
                        for (size_t i = 0; i < value.GetArraySize(); ++i)
                        {
                            ReadLayer(value.GetArrayElement(i), IndexPath(path, i), definition);
                        }
                    }
                });

                for (size_t i = 0; i < definition.Groups.size(); ++i)
                {
                    if (!m_GroupCanPlay[i])
                    {
                        Reject(Reason::GroupZeroWeight, MemberPath("groups", definition.Groups[i]), "全層の最大の重みが 0 です");
                    }
                }
            }

        private:
            const IAmbienceSoundLookup& m_Lookup;
            AmbienceReloadReport& m_Report;
            VariableArray<uint8_t> m_GroupCanPlay;

            void Reject(Reason reason, const String& path, const String& detail)
            {
                m_Report.Diagnostics.push_back({reason, path, path.empty() ? detail : path + "：" + detail});
            }

            template <size_t N, typename Visitor>
            void ReadObject(JsonValue object, const String& path, const Field (&fields)[N], Visitor visit)
            {
                if (!object.IsObject())
                {
                    Reject(Reason::InvalidValue, path, "オブジェクトが必要です");
                    return;
                }
                bool seen[N]{};
                for (size_t i = 0; i < object.GetObjectSize(); ++i)
                {
                    const auto& name = object.GetMemberName(i);
                    const String memberPath = MemberPath(path, name);
                    const auto field = std::find_if(fields, fields + N, [&](const Field& entry) { return name == entry.Name; });
                    if (field == fields + N)
                    {
                        Reject(Reason::UnknownKey, memberPath, "未知のキーです");
                        continue;
                    }
                    const auto index = field - fields;
                    if (seen[index])
                    {
                        Reject(Reason::InvalidValue, memberPath, "同じキーが複数あります");
                    }
                    seen[index] = true;
                    visit(name, object.GetMemberValue(i), memberPath);
                }
                for (size_t i = 0; i < N; ++i)
                {
                    if (fields[i].bRequired && !seen[i])
                    {
                        Reject(Reason::MissingField, MemberPath(path, fields[i].Name), "必須のキーがありません");
                    }
                }
            }

            bool ReadNumber(JsonValue value, const String& path, double minimum, double maximum, float& result)
            {
                const double number = value.AsNumber();
                if (!value.IsNumber() || !std::isfinite(number) || number < minimum || number > maximum)
                {
                    Reject(Reason::InvalidValue, path, "許容範囲内の有限な数が必要です");
                    return false;
                }
                result = static_cast<float>(number);
                return true;
            }

            void ReadCurve(JsonValue value, const String& path, bool bPitch, AmbienceCurve& curve)
            {
                if (!value.IsArray() || value.GetArraySize() == 0)
                {
                    Reject(Reason::InvalidValue, path, "曲線には一つ以上の点が必要です");
                    return;
                }
                float previousX = 0.0f;
                bool bHasPreviousX = false;
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    const auto pair = value.GetArrayElement(i);
                    const String pointPath = IndexPath(path, i);
                    if (!pair.IsArray() || pair.GetArraySize() != 2)
                    {
                        Reject(Reason::InvalidValue, pointPath, "点には x と y の二つの数が必要です");
                        continue;
                    }
                    AmbienceCurvePoint point;
                    const bool bValidX = ReadNumber(pair.GetArrayElement(0), IndexPath(pointPath, 0), -FloatMax, FloatMax, point.X);
                    const bool bValidY = ReadNumber(pair.GetArrayElement(1), IndexPath(pointPath, 1),
                                                    bPitch ? -12.0 : 0.0, bPitch ? 12.0 : 1.0, point.Y);
                    if (bValidX)
                    {
                        if (bHasPreviousX && previousX >= point.X)
                        {
                            Reject(Reason::NonMonotonicCurve, pointPath, "曲線の x は狭義単調増加にしてください");
                        }
                        previousX = point.X;
                        bHasPreviousX = true;
                    }
                    if (bValidX && bValidY)
                    {
                        curve.Points.push_back(point);
                    }
                }
            }

            void ReadCurves(JsonValue object, const String& path, bool bPitch, VariableArray<AmbienceInputCurve>& curves)
            {
                if (!object.IsObject())
                {
                    Reject(Reason::InvalidValue, path, "入力名と曲線のオブジェクトが必要です");
                    return;
                }
                bool seen[kAudioEnvironmentInputCount]{};
                for (size_t i = 0; i < object.GetObjectSize(); ++i)
                {
                    const auto& name = object.GetMemberName(i);
                    const String memberPath = MemberPath(path, name);
                    AmbienceInputCurve entry;
                    const bool bKnown = TryParseAudioEnvironmentInputName(name, entry.Input);
                    if (!bKnown)
                    {
                        Reject(Reason::UnknownInput, memberPath, "未知の環境入力です");
                    }
                    else
                    {
                        const auto index = static_cast<uint32_t>(entry.Input);
                        if (seen[index])
                        {
                            Reject(Reason::InvalidValue, memberPath, "同じ入力の曲線が複数あります");
                        }
                        seen[index] = true;
                    }
                    ReadCurve(object.GetMemberValue(i), memberPath, bPitch, entry.Curve);
                    if (bKnown)
                    {
                        curves.push_back(std::move(entry));
                    }
                }
            }

            void ReadOffset(JsonValue value, const String& path, Math::Vector3& offset)
            {
                if (!value.IsArray() || value.GetArraySize() != 3)
                {
                    Reject(Reason::InvalidValue, path, "変位には三つの座標が必要です");
                    return;
                }
                ReadNumber(value.GetArrayElement(0), IndexPath(path, 0), -FloatMax, FloatMax, offset.x);
                ReadNumber(value.GetArrayElement(1), IndexPath(path, 1), -FloatMax, FloatMax, offset.y);
                ReadNumber(value.GetArrayElement(2), IndexPath(path, 2), -FloatMax, FloatMax, offset.z);
            }

            void CheckSound(const String& name, const String& path, AmbienceLayerDefinition& layer)
            {
                layer.Sound = Core::Identity(name);
                const auto info = m_Lookup.FindSound(layer.Sound);
                if (!info.bExists)
                {
                    Reject(Reason::MissingSound, path, "未定義の音です：" + name);
                    return;
                }
                if (!info.bLoop)
                {
                    Reject(Reason::NonLoopingSound, path, "環境音にはループする音が必要です：" + name);
                }
                if (layer.Spatial == SoundSpatialMode::ThreeD && info.bHasStereoClip)
                {
                    Reject(Reason::SpatialStereoClip, path, "3D の音にステレオのクリップが含まれます：" + name);
                }
            }

            void AssignGroup(const String& name, AmbienceDefinition& definition, AmbienceLayerDefinition& layer,
                             bool bValidGainCurves)
            {
                auto& groups = definition.Groups;
                const auto found = std::find(groups.begin(), groups.end(), name);
                if (found == groups.end())
                {
                    layer.GroupIndex = static_cast<uint32_t>(groups.size());
                    groups.push_back(name);
                    m_GroupCanPlay.push_back(false);
                }
                else
                {
                    layer.GroupIndex = static_cast<uint32_t>(found - groups.begin());
                }

                // 実行時と同じ float の積で求めた最大の重みが正の層が 1 つでもあれば、グループは鳴りうる。
                // 積が 0 に丸まる層は鳴らない。
                // 不正な曲線がある層は判定を保留し、二次的な診断を出さない。
                if (!bValidGainCurves || ExceedsAmbienceGroupSilence(layer.EvaluateMaxWeight()))
                {
                    m_GroupCanPlay[layer.GroupIndex] = true;
                }
            }

            void ReadLayer(JsonValue object, const String& path, AmbienceDefinition& definition)
            {
                constexpr Field fields[] = {{"id", true}, {"sound", true}, {"bus"}, {"curves", true}, {"tau_sec"},
                                            {"pitch_curve"}, {"spatial"}, {"group"}, {"offset"}};
                AmbienceLayerDefinition layer;
                String soundName;
                String groupName;
                bool bValidGainCurves = false;
                ReadObject(object, path, fields, [&](const String& name, JsonValue value, const String& memberPath)
                {
                    if (name == "id" || name == "sound" || name == "group")
                    {
                        if (!value.IsString() || value.AsString().empty())
                        {
                            Reject(Reason::InvalidValue, memberPath, "空でない名前が必要です");
                        }
                        else if (name == "id")
                        {
                            layer.Id = value.AsString();
                            if (std::any_of(definition.Layers.begin(), definition.Layers.end(),
                                [&](const AmbienceLayerDefinition& prior) { return prior.Id == layer.Id; }))
                            {
                                Reject(Reason::DuplicateLayer, memberPath, "層の id が重複しています：" + layer.Id);
                            }
                        }
                        else if (name == "sound")
                        {
                            soundName = value.AsString();
                        }
                        else
                        {
                            groupName = value.AsString();
                        }
                    }
                    else if (name == "bus")
                    {
                        if (!value.IsString() || !TryParseAudioBusName(value.AsString(), layer.Bus) || layer.Bus == AudioBusId::Master)
                        {
                            Reject(Reason::InvalidValue, memberPath, "master 以外の有効なバス名が必要です");
                        }
                    }
                    else if (name == "curves")
                    {
                        const auto previousCount = m_Report.Diagnostics.size();
                        ReadCurves(value, memberPath, false, layer.GainCurves);
                        bValidGainCurves = m_Report.Diagnostics.size() == previousCount;
                    }
                    else if (name == "tau_sec")
                    {
                        if (ReadNumber(value, memberPath, 0.0, FloatMax, layer.TimeConstantSeconds) && layer.TimeConstantSeconds <= 0.0f)
                        {
                            Reject(Reason::InvalidValue, memberPath, "時定数は 0 より大きい値にしてください");
                        }
                    }
                    else if (name == "pitch_curve")
                    {
                        ReadCurves(value, memberPath, true, layer.PitchCurves);
                    }
                    else if (name == "spatial")
                    {
                        if (value.AsString() == "3d")
                        {
                            layer.Spatial = SoundSpatialMode::ThreeD;
                        }
                        else if (value.AsString() != "2d")
                        {
                            Reject(Reason::InvalidValue, memberPath, "空間形式は 2d または 3d を指定してください");
                        }
                    }
                    else
                    {
                        ReadOffset(value, memberPath, layer.Offset);
                    }
                });

                // 音と変位の条件は空間形式に依存するため、全キーを読んだ後に検査する。
                if (object.HasMember("offset") && layer.Spatial == SoundSpatialMode::TwoD)
                {
                    Reject(Reason::InvalidValue, MemberPath(path, "offset"), "変位を指定できるのは 3D の層だけです");
                }
                if (!soundName.empty())
                {
                    CheckSound(soundName, MemberPath(path, "sound"), layer);
                }
                if (!groupName.empty())
                {
                    AssignGroup(groupName, definition, layer, bValidGainCurves);
                }
                definition.Layers.push_back(std::move(layer));
            }
        };
    } // 無名名前空間

    float AmbienceCurve::Evaluate(float x) const
    {
        if (Points.empty())
        {
            return 0.0f;
        }
        if (!std::isfinite(x))
        {
            return Points.front().Y;
        }
        const auto right = std::lower_bound(Points.begin(), Points.end(), x,
            [](const AmbienceCurvePoint& point, float input) { return point.X < input; });
        if (right == Points.end())
        {
            return Points.back().Y;
        }
        if (right == Points.begin() || right->X == x)
        {
            return right->Y;
        }
        const auto& left = *(right - 1);
        const double t = (static_cast<double>(x) - left.X) / (static_cast<double>(right->X) - left.X);
        return static_cast<float>(std::lerp(static_cast<double>(left.Y), static_cast<double>(right->Y), t));
    }

    float AmbienceCurve::GetMaxYInRange(float minX, float maxX) const
    {
        if (Points.empty())
        {
            return 0.0f;
        }
        const float rightY = maxX == std::numeric_limits<float>::infinity() ? Points.back().Y : Evaluate(maxX);
        float maxY = (std::max)(Evaluate(minX), rightY);
        for (const auto& point : Points)
        {
            if (minX < point.X && point.X < maxX)
            {
                maxY = (std::max)(maxY, point.Y);
            }
        }
        return maxY;
    }

    float AmbienceLayerDefinition::EvaluateWeight(const AudioEnvironmentSample& sample) const
    {
        float weight = 1.0f;
        for (const auto& entry : GainCurves)
        {
            weight *= entry.Curve.Evaluate(GetAudioEnvironmentInputValue(sample, entry.Input));
        }
        return ClampFinite(weight, 0.0f, 1.0f);
    }

    float AmbienceLayerDefinition::EvaluateMaxWeight() const
    {
        float weight = 1.0f;
        for (const auto& entry : GainCurves)
        {
            const auto range = GetInputRange(entry.Input);
            weight *= entry.Curve.GetMaxYInRange(range.Min, range.Max);
        }
        return ClampFinite(weight, 0.0f, 1.0f);
    }

    float AmbienceLayerDefinition::EvaluatePitchSemitones(const AudioEnvironmentSample& sample) const
    {
        float semitones = 0.0f;
        for (const auto& entry : PitchCurves)
        {
            semitones += entry.Curve.Evaluate(GetAudioEnvironmentInputValue(sample, entry.Input));
        }
        return ClampFinite(semitones, -12.0f, 12.0f);
    }

    bool ParseAmbienceDefinition(Core::Container::Span<const uint8_t> jsonBytes, const IAmbienceSoundLookup& lookup,
                                 AmbienceDefinition& outDefinition, AmbienceReloadReport& outReport)
    {
        outReport = {};
        if (!jsonBytes.data() || jsonBytes.empty())
        {
            outReport.Diagnostics.push_back({Reason::ParseError, {}, "環境音定義の JSON が空です"});
            return false;
        }
        if (jsonBytes.size() >= 3 && jsonBytes[0] == 0xef && jsonBytes[1] == 0xbb && jsonBytes[2] == 0xbf)
        {
            jsonBytes = {jsonBytes.data() + 3, jsonBytes.size() - 3};
        }
        Core::JsonDocument document;
        String error;
        if (!Core::JsonDocument::TryParseUtf8(jsonBytes, document, &error))
        {
            outReport.Diagnostics.push_back({Reason::ParseError, {}, "環境音定義の JSON を解析できません：" + error});
            return false;
        }
        AmbienceDefinition candidate;
        DefinitionReader(lookup, outReport).Read(document.GetRoot(), candidate);
        if (!outReport.Diagnostics.empty())
        {
            return false;
        }
        outDefinition = std::move(candidate);
        outReport.bAccepted = true;
        outReport.LayerCount = static_cast<uint32_t>(outDefinition.Layers.size());
        return true;
    }
} // 名前空間 NorvesLib::Modules::Audio::Private

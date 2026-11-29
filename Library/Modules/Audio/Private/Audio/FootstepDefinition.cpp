// 版 1 の足音定義を検査し、接地時に使う曲線とキーの索引を構築する。
#include "Audio/FootstepDefinition.h"

#include "Text/IdentityPool.h"
#include "Text/JsonDocument.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        using Core::JsonValue;
        using Core::Container::String;
        using Core::Container::StringView;
        using Core::Container::VariableArray;
        using Reason = FootstepRejectReason;

        constexpr char KeyPrefix[] = "footstep.";
        constexpr size_t PrefixLength = sizeof(KeyPrefix) - 1;
        constexpr double FloatMax = (std::numeric_limits<float>::max)();

        char LowerAscii(char ch)
        {
            return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + ('a' - 'A')) : ch;
        }

        String LowerName(String name)
        {
            for (char& ch : name)
            {
                ch = LowerAscii(ch);
            }
            return name;
        }

        bool IsName(StringView name)
        {
            return !name.empty() && std::all_of(name.begin(), name.end(), [](char ch) {
                return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
            });
        }

        bool HasGait(const VariableArray<String>& names, StringView gait)
        {
            return std::any_of(names.begin(), names.end(), [gait](const String& name) {
                return StringView(name) == gait;
            });
        }

        bool IsEntryKey(StringView key, const VariableArray<String>& names, StringView& gait, StringView& surface)
        {
            if (key.size() <= PrefixLength || key.substr(0, PrefixLength) != StringView(KeyPrefix))
            {
                return false;
            }
            const auto separator = key.find('.', PrefixLength);
            if (separator == StringView::npos)
            {
                return false;
            }
            gait = key.substr(PrefixLength, separator - PrefixLength);
            surface = key.substr(separator + 1);
            return (gait == StringView("default") || HasGait(names, gait)) && IsName(surface);
        }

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
            DefinitionReader(const IFootstepSoundLookup& lookup, FootstepReloadReport& report)
                : m_Lookup(lookup), m_Report(report) {}

            void Read(JsonValue root, FootstepDefinition& definition)
            {
                constexpr Field fields[] = {{"version", true}, {"gait_names", true}, {"no_repeat"}, {"wetness"},
                                            {"puddle"}, {"intensity"}, {"entries", true}};
                ReadObject(root, {}, fields, [&](const String& name, JsonValue value, const String& path) {
                    if (name == "version")
                    {
                        if (!value.IsNumber() || value.AsNumber() != 1.0)
                        {
                            Reject(Reason::UnsupportedVersion, path, "対応する足音定義の版は 1 です");
                        }
                    }
                    else if (name == "gait_names")
                    {
                        ReadGaits(value, path, definition.GaitNames);
                    }
                    else if (name == "no_repeat")
                    {
                        ReadBool(value, path, definition.bNoRepeat);
                    }
                    else if (name == "wetness")
                    {
                        ReadThresholds(value, path, false, definition);
                    }
                    else if (name == "puddle")
                    {
                        ReadThresholds(value, path, true, definition);
                    }
                    else if (name == "intensity")
                    {
                        ReadIntensity(value, path, definition);
                    }
                    else
                    {
                        ReadEntries(value, path, definition);
                    }
                });
            }

        private:
            const IFootstepSoundLookup& m_Lookup;
            FootstepReloadReport& m_Report;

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
                for (size_t i = 0; i < object.GetObjectSize(); ++i)
                {
                    const auto& name = object.GetMemberName(i);
                    if (std::none_of(fields, fields + N, [&](const Field& field) { return name == field.Name; }))
                    {
                        Reject(Reason::UnknownKey, MemberPath(path, name), "未知のキーです");
                    }
                }
                // 宣言順に読み、JSON の並びにかかわらず項目より先に歩様、層より先に無音の指定を確定する。
                for (const auto& field : fields)
                {
                    bool found = false;
                    for (size_t i = 0; i < object.GetObjectSize(); ++i)
                    {
                        const auto& name = object.GetMemberName(i);
                        if (name != field.Name)
                        {
                            continue;
                        }
                        const String memberPath = MemberPath(path, name);
                        if (found)
                        {
                            Reject(Reason::DuplicateKey, memberPath, "同じキーが複数あります");
                        }
                        found = true;
                        visit(name, object.GetMemberValue(i), memberPath);
                    }
                    if (field.bRequired && !found)
                    {
                        Reject(Reason::MissingField, MemberPath(path, field.Name), "必須のキーがありません");
                    }
                }
            }

            void ReadBool(JsonValue value, const String& path, bool& result)
            {
                if (!value.IsBoolean())
                {
                    Reject(Reason::InvalidValue, path, "真偽値が必要です");
                    return;
                }
                result = value.AsBool();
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

            bool CheckArray(JsonValue value, const String& path)
            {
                if (value.IsArray() && value.GetArraySize() > 0)
                {
                    return true;
                }
                Reject(Reason::InvalidValue, path, "空でない配列が必要です");
                return false;
            }

            void ReadGaits(JsonValue value, const String& path, VariableArray<String>& names)
            {
                if (!CheckArray(value, path))
                {
                    return;
                }
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    const JsonValue element = value.GetArrayElement(i);
                    const String itemPath = IndexPath(path, i);
                    if (!element.IsString())
                    {
                        Reject(Reason::InvalidValue, itemPath, "歩様の名前には文字列が必要です");
                        continue;
                    }
                    String name = LowerName(element.AsString());
                    if (!IsName(name) || name == "default")
                    {
                        Reject(Reason::InvalidValue, itemPath, "使えない歩様名です：" + name);
                    }
                    else if (HasGait(names, name))
                    {
                        Reject(Reason::DuplicateKey, itemPath, "歩様名が重複しています：" + name);
                    }
                    else
                    {
                        names.push_back(std::move(name));
                    }
                }
            }

            void ReadSounds(JsonValue value, const String& path, VariableArray<SoundId>& sounds)
            {
                if (!CheckArray(value, path))
                {
                    return;
                }
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    const JsonValue element = value.GetArrayElement(i);
                    const String itemPath = IndexPath(path, i);
                    const auto& name = element.AsString();
                    if (!element.IsString() || name.empty())
                    {
                        Reject(Reason::InvalidValue, itemPath, "空でない音の名前が必要です");
                        continue;
                    }
                    const SoundId id = Core::Identity(name);
                    const auto info = m_Lookup.FindSound(id);
                    if (!info.bExists)
                    {
                        Reject(Reason::MissingSound, itemPath, "未定義の音です：" + name);
                    }
                    else if (info.bHasStereoClip)
                    {
                        Reject(Reason::SpatialStereoClip, itemPath, "ステレオのクリップを含む音です：" + name);
                    }
                    else
                    {
                        sounds.push_back(id);
                    }
                }
            }

            void ReadThresholds(JsonValue value, const String& path, bool puddle, FootstepDefinition& definition)
            {
                const Field fields[] = {{puddle ? "begin_depth" : "begin", true}, {puddle ? "full_depth" : "end", true}};
                float& begin = puddle ? definition.PuddleBeginDepth : definition.WetBegin;
                float& end = puddle ? definition.PuddleFullDepth : definition.WetEnd;
                const double maximum = puddle ? FloatMax : 1.0;
                bool validBegin = false;
                bool validEnd = false;
                auto read = [&](const String& name, JsonValue member, const String& memberPath) {
                    if (name == fields[0].Name)
                    {
                        validBegin = ReadNumber(member, memberPath, 0.0, maximum, begin);
                    }
                    else if (name == fields[1].Name)
                    {
                        validEnd = ReadNumber(member, memberPath, 0.0, maximum, end);
                    }
                    else
                    {
                        ReadSounds(member, memberPath, definition.Splash);
                    }
                };
                if (puddle)
                {
                    definition.bHasPuddle = true;
                    const Field puddleFields[] = {fields[0], fields[1], {"splash", true}};
                    ReadObject(value, path, puddleFields, read);
                }
                else
                {
                    ReadObject(value, path, fields, read);
                }
                if (validBegin && validEnd && begin >= end)
                {
                    Reject(Reason::InvalidValue, MemberPath(path, fields[1].Name), "終点は始点より大きい値が必要です");
                }
            }

            void ReadCurve(JsonValue value, const String& path, double minY, double maxY, FootstepCurve& curve)
            {
                if (!value.IsArray() || value.GetArraySize() < 2)
                {
                    Reject(Reason::InvalidValue, path, "曲線には二点以上の配列が必要です");
                }
                curve.Points.clear();
                float previousX = 0.0f;
                bool hasPrevious = false;
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    const JsonValue pair = value.GetArrayElement(i);
                    const String pointPath = IndexPath(path, i);
                    if (!pair.IsArray() || pair.GetArraySize() != 2)
                    {
                        Reject(Reason::InvalidValue, pointPath, "制御点には [x, y] が必要です");
                        continue;
                    }
                    FootstepCurvePoint point;
                    const String xPath = IndexPath(pointPath, 0);
                    const bool validX = ReadNumber(pair.GetArrayElement(0), xPath, -FloatMax, FloatMax, point.X);
                    const bool validY = ReadNumber(pair.GetArrayElement(1), IndexPath(pointPath, 1), minY, maxY, point.Y);
                    if (validX)
                    {
                        if (hasPrevious && point.X <= previousX)
                        {
                            Reject(Reason::NonMonotonicCurve, xPath, "曲線の x は前の点より大きい値が必要です");
                        }
                        previousX = point.X;
                        hasPrevious = true;
                    }
                    if (validX && validY)
                    {
                        curve.Points.push_back(point);
                    }
                }
            }

            void ReadIntensity(JsonValue value, const String& path, FootstepDefinition& definition)
            {
                constexpr Field fields[] = {{"volume"}, {"pitch_semitones"}};
                ReadObject(value, path, fields, [&](const String& name, JsonValue member, const String& memberPath) {
                    if (name == "volume")
                    {
                        ReadCurve(member, memberPath, 0.0, 4.0, definition.IntensityVolume);
                    }
                    else
                    {
                        ReadCurve(member, memberPath, -24.0, 24.0, definition.IntensityPitch);
                    }
                });
            }

            void ReadEntry(JsonValue value, const String& path, FootstepEntry& entry)
            {
                constexpr Field fields[] = {{"silent"}, {"dry"}, {"wet"}};
                ReadObject(value, path, fields, [&](const String& name, JsonValue member, const String& memberPath) {
                    if (name == "silent")
                    {
                        ReadBool(member, memberPath, entry.bSilent);
                        return;
                    }
                    if (entry.bSilent)
                    {
                        Reject(Reason::InvalidValue, memberPath, "無音の項目に音の層は指定できません");
                    }
                    ReadSounds(member, memberPath, name == "dry" ? entry.Dry : entry.Wet);
                });
                if (value.IsObject() && !entry.bSilent && !value.HasMember("dry"))
                {
                    Reject(Reason::MissingField, MemberPath(path, "dry"), "足音に乾いた層が必要です");
                }
            }

            void ReadEntries(JsonValue value, const String& path, FootstepDefinition& definition)
            {
                if (!value.IsObject() || value.GetObjectSize() == 0 || value.GetObjectSize() > UINT32_MAX)
                {
                    Reject(Reason::InvalidValue, path, "一件以上の足音を収めたオブジェクトが必要です");
                    return;
                }
                for (size_t i = 0; i < value.GetObjectSize(); ++i)
                {
                    const auto& name = value.GetMemberName(i);
                    const String entryPath = MemberPath(path, name);
                    FootstepEntry entry;
                    entry.Key = LowerName(name);
                    StringView gait, surface;
                    if (!IsEntryKey(entry.Key, definition.GaitNames, gait, surface))
                    {
                        Reject(Reason::InvalidKey, entryPath, "足音のキーの形式または歩様名が不正です");
                    }
                    else
                    {
                        uint64_t hash;
                        (void)ComputeFootstepKeyHash(gait, surface, hash);
                        const auto index = static_cast<uint32_t>(definition.Entries.size());
                        if (!definition.EntryIndexByHash.emplace(hash, index).second)
                        {
                            Reject(Reason::DuplicateKey, entryPath, "小文字のキーまたはそのハッシュが重複しています");
                        }
                    }
                    ReadEntry(value.GetMemberValue(i), entryPath, entry);
                    definition.Entries.push_back(std::move(entry));
                }
            }
        };
    } // namespace

    float FootstepCurve::Evaluate(float x) const
    {
        if (Points.empty())
        {
            return 0.0f;
        }
        const auto right = std::lower_bound(Points.begin(), Points.end(), x,
            [](const FootstepCurvePoint& point, float input) { return point.X < input; });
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

    bool ComputeFootstepKeyHash(StringView gait, StringView surface, uint64_t& outHash)
    {
        constexpr uint64_t prefixHash = Core::Fnv1aRaw(KeyPrefix, PrefixLength);
        uint64_t hash = prefixHash;
        auto appendByte = [&hash](char ch) {
            hash ^= static_cast<uint64_t>(ch);
            hash *= 1099511628211ULL;
        };
        for (char ch : gait)
        {
            appendByte(LowerAscii(ch));
        }
        appendByte('.');
        for (char ch : surface)
        {
            appendByte(LowerAscii(ch));
        }
        outHash = hash == 0 ? 1u : hash;
        return true;
    }

    bool ParseFootstepDefinition(Core::Container::Span<const uint8_t> jsonBytes, const IFootstepSoundLookup& lookup,
                                 FootstepDefinition& outDefinition, FootstepReloadReport& outReport)
    {
        outReport = {};
        if (!jsonBytes.data() || jsonBytes.empty())
        {
            outReport.Diagnostics.push_back({Reason::ParseError, {}, "足音定義の JSON が空です"});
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
            outReport.Diagnostics.push_back({Reason::ParseError, {}, "足音定義の JSON を解析できません：" + error});
            return false;
        }
        FootstepDefinition candidate;
        DefinitionReader(lookup, outReport).Read(document.GetRoot(), candidate);
        if (!outReport.Diagnostics.empty())
        {
            return false;
        }
        outDefinition = std::move(candidate);
        outReport.bAccepted = true;
        outReport.EntryCount = static_cast<uint32_t>(outDefinition.Entries.size());
        return true;
    }
} // namespace NorvesLib::Modules::Audio::Private

// 版 1 の音イベント定義を検査し、イベント名から再生設定を引く表を構築する。
#include "Audio/AudioEventDefinition.h"

#include "Container/Set.h"
#include "Container/StringView.h"
#include "Text/JsonDocument.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        using Core::JsonValue;
        using Core::Container::String;
        using Core::Container::StringView;
        using Reason = AudioEventRejectReason;

        String MemberPath(const String& parent, const String& name)
        {
            return parent.empty() ? name : parent + '.' + name;
        }

        bool IsEventName(StringView name)
        {
            return !name.empty() && name.size() <= 128 && name.front() != '.' && name.back() != '.' &&
                   std::all_of(name.begin(), name.end(), [](char ch) {
                       return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                              ch == '.' || ch == '_' || ch == '-';
                   });
        }

        class DefinitionReader
        {
        public:
            DefinitionReader(const IAudioEventSoundLookup& lookup, AudioEventReloadReport& report)
                : m_Lookup(lookup), m_Report(report) {}

            void Read(JsonValue root, AudioEventDefinition& definition)
            {
                if (!root.IsObject())
                {
                    Reject(Reason::ParseError, {}, "音イベント定義の最上位にはオブジェクトが必要です");
                    return;
                }
                for (size_t i = 0; i < root.GetObjectSize(); ++i)
                {
                    const String& name = root.GetMemberName(i);
                    const JsonValue value = root.GetMemberValue(i);
                    if (name == "version")
                    {
                        if (!value.IsNumber())
                        {
                            Reject(Reason::InvalidValue, name, "版には数値が必要です");
                        }
                        else if (value.AsNumber() != 1.0)
                        {
                            Reject(Reason::UnsupportedVersion, name, "対応する音イベント定義の版は 1 です");
                        }
                    }
                    else if (name == "events")
                    {
                        ReadEvents(value, name, definition);
                    }
                    else
                    {
                        Reject(Reason::UnknownKey, name, "未知のキーです");
                    }
                }
                RequireMember(root, {}, "version");
                RequireMember(root, {}, "events");
            }

        private:
            const IAudioEventSoundLookup& m_Lookup;
            AudioEventReloadReport& m_Report;

            void Reject(Reason reason, const String& path, const String& detail)
            {
                m_Report.Diagnostics.push_back({reason, path, path.empty() ? detail : path + "：" + detail});
            }

            void RequireMember(JsonValue object, const String& path, const char* name)
            {
                if (!object.HasMember(name))
                {
                    Reject(Reason::MissingField, MemberPath(path, name), "必須のキーがありません");
                }
            }

            void ReadEvents(JsonValue events, const String& path, AudioEventDefinition& definition)
            {
                if (!events.IsObject())
                {
                    Reject(Reason::InvalidValue, path, "イベント名をキーとするオブジェクトが必要です");
                    return;
                }
                if (events.GetObjectSize() > UINT32_MAX - definition.Entries.size())
                {
                    Reject(Reason::InvalidValue, path, "イベント数が上限を超えています");
                    return;
                }

                // 不正な名前も重複を診断する。文字列は JSON から借り、Identity には登録しない。
                Core::Container::Set<StringView> invalidNames;
                for (size_t i = 0; i < events.GetObjectSize(); ++i)
                {
                    const String& name = events.GetMemberName(i);
                    const String entryPath = MemberPath(path, name);
                    AudioEventEntry entry;
                    bool inserted;
                    if (IsEventName(name))
                    {
                        entry.Name = Core::Identity(name);
                        const auto index = static_cast<uint32_t>(definition.Entries.size());
                        inserted = definition.EntryIndexByName.emplace(entry.Name, index).second;
                    }
                    else
                    {
                        Reject(Reason::InvalidName, entryPath, "イベント名は 1～128 バイトの英小文字・数字・ピリオド・下線・ハイフンで指定し、両端のピリオドは除いてください");
                        inserted = invalidNames.emplace(name).second;
                    }
                    if (!inserted)
                    {
                        Reject(Reason::DuplicateName, entryPath, "イベント名が重複しています");
                    }
                    ReadEntry(events.GetMemberValue(i), entryPath, entry);
                    definition.Entries.push_back(std::move(entry));
                }
            }

            void ReadRange(JsonValue value, const String& path, double minimum, double maximum, float& result,
                           const char* detail)
            {
                const double number = value.AsNumber();
                if (!value.IsNumber() || !std::isfinite(number) || number < minimum || number > maximum)
                {
                    Reject(Reason::InvalidValue, path, detail);
                    return;
                }
                result = static_cast<float>(number);
            }

            void ReadSound(JsonValue value, const String& path, AudioEventEntry& entry)
            {
                const String& name = value.AsString();
                if (!value.IsString() || name.empty())
                {
                    Reject(Reason::InvalidValue, path, "空でない音の名前が必要です");
                    return;
                }
                entry.Sound = Core::Identity(name);
                const AudioEventSoundInfo info = m_Lookup.FindSound(entry.Sound);
                if (!info.bExists)
                {
                    Reject(Reason::MissingSound, path, "未定義の音です：" + name);
                }
                else if (entry.bSpatial && info.bHasStereoClip)
                {
                    Reject(Reason::SpatialStereoClip, path, "3D 再生する音にステレオのクリップが含まれています：" + name);
                }
            }

            void ReadEntry(JsonValue object, const String& path, AudioEventEntry& entry)
            {
                if (!object.IsObject())
                {
                    Reject(Reason::InvalidValue, path, "イベントの再生設定にはオブジェクトが必要です");
                    return;
                }
                for (size_t i = 0; i < object.GetObjectSize(); ++i)
                {
                    const String& name = object.GetMemberName(i);
                    const JsonValue value = object.GetMemberValue(i);
                    const String memberPath = MemberPath(path, name);
                    if (name == "volume_db")
                    {
                        ReadRange(value, memberPath, -96.0, 12.0, entry.VolumeDb, "音量には −96～12 dB の有限な数が必要です");
                    }
                    else if (name == "pitch")
                    {
                        ReadRange(value, memberPath, -24.0, 24.0, entry.PitchSemitones, "ピッチには −24～24 半音の有限な数が必要です");
                    }
                    else if (name == "3d")
                    {
                        if (value.IsBoolean())
                        {
                            entry.bSpatial = value.AsBool();
                        }
                        else
                        {
                            Reject(Reason::InvalidValue, memberPath, "3D 再生の指定には真偽値が必要です");
                        }
                    }
                    else if (name == "duck_tag")
                    {
                        if (value.IsString())
                        {
                            entry.DuckTag = Core::Identity(value.AsString());
                        }
                        else
                        {
                            Reject(Reason::InvalidValue, memberPath, "ダッキングのタグには文字列が必要です");
                        }
                    }
                    else if (name != "sound")
                    {
                        Reject(Reason::UnknownKey, memberPath, "未知のキーです");
                    }
                }

                // 3d が sound より後に書かれていても、確定した再生方法で音を検査する。
                RequireMember(object, path, "sound");
                for (size_t i = 0; i < object.GetObjectSize(); ++i)
                {
                    if (object.GetMemberName(i) == "sound")
                    {
                        ReadSound(object.GetMemberValue(i), MemberPath(path, "sound"), entry);
                    }
                }
            }
        };
    } // namespace

    const AudioEventEntry* AudioEventDefinition::Find(Core::Identity name) const
    {
        const auto it = EntryIndexByName.find(name);
        return it == EntryIndexByName.end() ? nullptr : &Entries[it->second];
    }

    bool ParseAudioEventDefinition(Core::Container::Span<const uint8_t> jsonBytes, const IAudioEventSoundLookup& lookup,
                                   AudioEventDefinition& outDefinition, AudioEventReloadReport& outReport)
    {
        outReport = {};
        if (!jsonBytes.data() || jsonBytes.empty())
        {
            outReport.Diagnostics.push_back({Reason::ParseError, {}, "音イベント定義の JSON が空です"});
            return false;
        }
        if (jsonBytes.size() >= 3 && jsonBytes[0] == 0xef && jsonBytes[1] == 0xbb && jsonBytes[2] == 0xbf)
        {
            jsonBytes = {jsonBytes.data() + 3, jsonBytes.size() - 3};
        }
        Core::JsonDocument document;
        if (!Core::JsonDocument::TryParseUtf8(jsonBytes, document))
        {
            outReport.Diagnostics.push_back({Reason::ParseError, {}, "音イベント定義の JSON を解析できません"});
            return false;
        }

        AudioEventDefinition candidate;
        DefinitionReader(lookup, outReport).Read(document.GetRoot(), candidate);
        if (!outReport.Diagnostics.empty())
        {
            return false;
        }
        outDefinition = std::move(candidate);
        outReport.bAccepted = true;
        outReport.EventCount = static_cast<uint32_t>(outDefinition.Entries.size());
        return true;
    }
} // namespace NorvesLib::Modules::Audio::Private

// 散布の修正を ID で照合し、版 0 の JSON と一覧を同じ規則で検査する。
#include "Scatter/ScatterEdits.h"

#include "Asset/CookedSkeletalNameCodec.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include "Text/UnicodeText.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace NorvesLib::Core::Scatter
{
    using Container::AnsiString;
    using Container::Span;
    using Container::VariableArray;

    namespace
    {
        constexpr int64_t MaxExactInteger = 1LL << 53;

        // 64 ビット整数と float の最短の往復表現はいずれも 32 バイトに収まる。
        template<typename T>
        AnsiString Decimal(T value)
        {
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
            AnsiString text;
            text.append(buffer, static_cast<size_t>(result.ptr - buffer));
            return text;
        }

        template<typename T>
        int Compare(T a, T b)
        {
            return a < b ? -1 : a > b ? 1 : 0;
        }

        int CompareGroup(const ScatterEditRecord& a, const ScatterEditRecord& b)
        {
            if (const int species = a.Species.compare(b.Species))
            {
                return species;
            }
            if (a.Seed != b.Seed)
            {
                return Compare(a.Seed, b.Seed);
            }
            return Compare(a.MinSpacingMeters, b.MinSpacingMeters);
        }
    } // namespace

    const char* DescribeScatterEditMissReason(ScatterEditMissReason reason)
    {
        switch (reason)
        {
        case ScatterEditMissReason::UnknownSpecies:
            return "現在の散布設定にこの種がありません。";
        case ScatterEditMissReason::SeedChanged:
            return "乱数の種が変わりました。";
        case ScatterEditMissReason::SpacingChanged:
            return "最小間隔が変わりました。";
        case ScatterEditMissReason::CellNotPlaced:
            return "このセルに個体が置かれていません。";
        default:
            return "対象が見つからない理由は不明です。";
        }
    }

    int CompareScatterEditId(const ScatterEditRecord& a, const ScatterEditRecord& b)
    {
        const bool bAddA = a.Operation == ScatterEditOperation::Add;
        const bool bAddB = b.Operation == ScatterEditOperation::Add;
        if (bAddA != bAddB)
        {
            return bAddA ? 1 : -1;
        }
        if (bAddA)
        {
            return a.Name.compare(b.Name);
        }
        if (const int group = CompareGroup(a, b))
        {
            return group;
        }
        if (a.CellX != b.CellX)
        {
            return Compare(a.CellX, b.CellX);
        }
        return Compare(a.CellZ, b.CellZ);
    }

    AnsiString FormatScatterEditId(const ScatterEditRecord& record)
    {
        if (record.Operation == ScatterEditOperation::Add)
        {
            return "add:" + record.Name + "（" + record.Species + "）";
        }
        return record.Species + "/seed=" + Decimal(record.Seed) + "/spacing=" + Decimal(record.MinSpacingMeters)
            + "/cell=(" + Decimal(record.CellX) + "," + Decimal(record.CellZ) + ")";
    }

    const ScatterEditRecord* FindScatterEdit(const ScatterEditSet& set, const ScatterEditRecord& id)
    {
        for (const auto& record : set.Records)
        {
            if (CompareScatterEditId(record, id) == 0)
            {
                return &record;
            }
        }
        return nullptr;
    }

    namespace
    {
        bool IsSpeciesName(const AnsiString& name)
        {
            return !name.empty() && Asset::MeasureSkeletalNameEncoding<char>(2, {name.data(), name.size()}).Succeeded();
        }

        bool IsAddedName(const AnsiString& name)
        {
            if (name.empty() || name.size() > 128)
            {
                return false;
            }
            bool bControl = false;
            const bool bValid = TextDetail::ForEachUnicodeScalar<char>({name.data(), name.size()}, [&](uint32_t ch)
            {
                bControl |= ch < 0x20 || (ch >= 0x7f && ch <= 0x9f);
            });
            return bValid && !bControl;
        }

        bool IsPositiveFloat(double value)
        {
            const float narrowed = static_cast<float>(value);
            return std::isfinite(value) && std::isfinite(narrowed) && narrowed > 0;
        }

        bool IsDefaultZero(double value)
        {
            return value == 0 && !std::signbit(value);
        }

        const char* RecordError(const ScatterEditRecord& record)
        {
            if (record.Operation == ScatterEditOperation::Add)
            {
                if (record.CellX != 0 || record.CellZ != 0)
                {
                    return "add に cell は指定できません。";
                }
                if (!IsAddedName(record.Name))
                {
                    return "add の name は制御文字を含まない 1～128 バイトの UTF-8 で指定してください。";
                }
                if (!record.bHasPosition || !record.bHasYaw || !record.bHasScale)
                {
                    return "add には position、yaw_deg、scale が必要です。";
                }
            }
            else
            {
                if (record.Operation != ScatterEditOperation::Remove && record.Operation != ScatterEditOperation::Modify)
                {
                    return "op が不明です。";
                }
                if (!record.Name.empty())
                {
                    return "name は add でのみ指定できます。";
                }
                if (record.CellX < -MaxExactInteger || record.CellX > MaxExactInteger ||
                    record.CellZ < -MaxExactInteger || record.CellZ > MaxExactInteger)
                {
                    return "cell の座標の絶対値が 2^53 を超えています。";
                }
                const bool bHasChanges = record.bHasPosition || record.bHasHeightOffset || record.bHasYaw || record.bHasScale;
                if (record.Operation == ScatterEditOperation::Remove && bHasChanges)
                {
                    return "remove には op と cell だけを指定してください。";
                }
                if (record.Operation == ScatterEditOperation::Modify && !bHasChanges)
                {
                    return "modify には変更する項目が必要です。";
                }
            }

            // 保存時に値が失われないよう、未指定の欄も確かめる。
            if (!std::isfinite(record.PositionX) || !std::isfinite(record.PositionZ) ||
                !std::isfinite(record.HeightOffsetMeters) || !std::isfinite(record.YawDegrees))
            {
                return "位置、高さの差、回転角は有限の数で指定してください。";
            }
            if (!IsPositiveFloat(record.Scale))
            {
                return "scale は float に変換しても正の有限値になる数で指定してください。";
            }
            if ((!record.bHasPosition && (!IsDefaultZero(record.PositionX) || !IsDefaultZero(record.PositionZ))) ||
                (!record.bHasHeightOffset && !IsDefaultZero(record.HeightOffsetMeters)) ||
                (!record.bHasYaw && !IsDefaultZero(record.YawDegrees)) || (!record.bHasScale && record.Scale != 1.0))
            {
                return "未指定の項目に初期値と異なる値があります。";
            }
            return nullptr;
        }

        AnsiString RecordLocation(const AnsiString& species, size_t index)
        {
            return "種「" + species + "」の記録（" + Decimal(index + 1) + " 件目） ";
        }

        bool SortAndCheckIds(ScatterEditSet& set, AnsiString& error)
        {
            auto& records = set.Records;
            std::sort(records.begin(), records.end(), [](const auto& a, const auto& b)
            {
                return CompareScatterEditId(a, b) < 0;
            });
            for (size_t i = 1; i < records.size(); ++i)
            {
                if (CompareScatterEditId(records[i - 1], records[i]) == 0)
                {
                    error = "修正の ID が重複しています。 " + FormatScatterEditId(records[i]);
                    if (records[i - 1].Species != records[i].Species)
                    {
                        error += " と " + FormatScatterEditId(records[i - 1]);
                    }
                    return false;
                }
            }
            return true;
        }

        bool PrepareCopy(const ScatterEditSet& set, ScatterEditSet& copy, AnsiString& error)
        {
            error.clear();
            for (size_t i = 0; i < set.Records.size(); ++i)
            {
                const auto& record = set.Records[i];
                if (!IsSpeciesName(record.Species))
                {
                    error = "記録 " + Decimal(i + 1) + " 件目の種の名前には NUL を含まない空でない UTF-8 が必要です。";
                    return false;
                }
                if (!IsPositiveFloat(record.MinSpacingMeters))
                {
                    error = RecordLocation(record.Species, i) + "min_spacing_m が正の有限値ではありません。";
                    return false;
                }
                if (const char* reason = RecordError(record))
                {
                    error = RecordLocation(record.Species, i) + reason;
                    return false;
                }
            }
            copy = set;
            return SortAndCheckIds(copy, error);
        }

        // JsonDocument は数を double に丸める。範囲外の整数には .0 を付け、
        // 2^53 + 1 が 2^53 に丸まっても整数欄で受理しない。実数欄での値は変わらない。
        bool ParseDocument(Span<const uint8_t> bytes, JsonDocument& document)
        {
            VariableArray<uint8_t> adjusted;
            size_t copied = 0;
            for (size_t i = 0; i < bytes.size();)
            {
                const auto ch = bytes[i++];
                if (ch == '"')
                {
                    while (i < bytes.size())
                    {
                        const auto unit = bytes[i++];
                        if (unit == '"')
                        {
                            break;
                        }
                        if (unit == '\\' && i < bytes.size())
                        {
                            ++i;
                        }
                    }
                    continue;
                }
                if (ch != '-' && !TextDetail::IsJsonDigit(ch))
                {
                    continue;
                }

                const size_t start = i - 1;
                bool bInteger = true;
                while (i < bytes.size())
                {
                    const auto unit = bytes[i];
                    if (!TextDetail::IsJsonDigit(unit) && unit != '.' && unit != 'e' && unit != 'E' &&
                        unit != '+' && unit != '-')
                    {
                        break;
                    }
                    bInteger &= TextDetail::IsJsonDigit(unit);
                    ++i;
                }
                if (bInteger && i - start < 16)
                {
                    continue;
                }

                const char* begin = reinterpret_cast<const char*>(bytes.data() + start);
                const char* end = begin + (i - start);
                double number = 0;
                const auto parsed = std::from_chars(begin, end, number);
                if (parsed.ec == std::errc::result_out_of_range && parsed.ptr == end)
                {
                    // 版 0 では null はどの欄でも不正。種と記録の番号を添えて報告できるようにする。
                    adjusted.insert(adjusted.end(), bytes.data() + copied, bytes.data() + start);
                    adjusted.insert(adjusted.end(), {'n', 'u', 'l', 'l'});
                    copied = i;
                }
                else if (bInteger)
                {
                    int64_t integer = 0;
                    const auto result = std::from_chars(begin, end, integer);
                    if (result.ec == std::errc::result_out_of_range || integer < -MaxExactInteger || integer > MaxExactInteger)
                    {
                        adjusted.insert(adjusted.end(), bytes.data() + copied, bytes.data() + i);
                        adjusted.insert(adjusted.end(), {'.', '0'});
                        copied = i;
                    }
                }
            }
            if (copied == 0)
            {
                return JsonDocument::TryParseUtf8(bytes, document);
            }
            adjusted.insert(adjusted.end(), bytes.data() + copied, bytes.data() + bytes.size());
            return JsonDocument::TryParseUtf8({adjusted.data(), adjusted.size()}, document);
        }

        const char* KeyError(JsonValue object, std::initializer_list<const char*> allowed)
        {
            if (!object.IsObject())
            {
                return "JSON オブジェクトが必要です。";
            }
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& key = object.GetMemberName(i);
                if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
                {
                    return "指定できないキーがあります。";
                }
                for (size_t j = 0; j < i; ++j)
                {
                    if (key == object.GetMemberName(j))
                    {
                        return "キーが重複しています。";
                    }
                }
            }
            return nullptr;
        }

        // 散布設定と同じ変換で、正規化や置換をせずに UTF-8 の名前を得る。
        bool ReadText(JsonValue value, AnsiString& out)
        {
            const auto& text = value.AsString();
            if (text.empty())
            {
                return false;
            }
            const Span<const Container::String::value_type> units(text.data(), text.size());
            const auto measured = Asset::MeasureSkeletalNameEncoding(2, units);
            if (!measured.Succeeded())
            {
                return false;
            }
            VariableArray<uint8_t> bytes(measured.ByteCount);
            if (!Asset::EncodeSkeletalWireName(2, units, {bytes.data(), bytes.size()}).Succeeded())
            {
                return false;
            }
            out.clear();
            out.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            return true;
        }

        bool ReadSeed(JsonValue value, uint64_t& seed)
        {
            if (value.IsIntegerLiteral() && value.AsNumber() >= 0 && value.AsNumber() <= MaxExactInteger)
            {
                seed = static_cast<uint64_t>(value.AsNumber());
                return true;
            }
            const auto& text = value.AsString();
            if (text.empty())
            {
                return false;
            }
            const char* end = text.data() + text.size();
            const auto result = std::from_chars(text.data(), end, seed);
            return result.ec == std::errc{} && result.ptr == end;
        }

        bool ReadCell(JsonValue value, int64_t& cell)
        {
            if (!value.IsIntegerLiteral() || std::abs(value.AsNumber()) > MaxExactInteger)
            {
                return false;
            }
            cell = value.AsInt64();
            return true;
        }

        bool ReadOptional(JsonValue object, const char* key, bool& bPresent, double& out)
        {
            const auto value = object.FindMember(key);
            bPresent = value.IsValid();
            if (!bPresent)
            {
                return true;
            }
            out = value.AsNumber();
            return value.IsNumber();
        }

        const char* ReadRecord(JsonValue object, ScatterEditRecord& record)
        {
            const auto& op = object.FindMember("op").AsString();
            if (op == "add")
            {
                record.Operation = ScatterEditOperation::Add;
                if (const char* reason = KeyError(object, {"op", "name", "position", "height_offset_m", "yaw_deg", "scale"}))
                {
                    return reason;
                }
                if (!ReadText(object.FindMember("name"), record.Name))
                {
                    return "add には空でない name が必要です。";
                }
            }
            else if (op == "remove" || op == "modify")
            {
                record.Operation = op == "remove" ? ScatterEditOperation::Remove : ScatterEditOperation::Modify;
                if (const char* reason = KeyError(object, {"op", "cell", "position", "height_offset_m", "yaw_deg", "scale"}))
                {
                    return reason;
                }
                const auto cell = object.FindMember("cell");
                if (cell.GetArraySize() != 2 || !ReadCell(cell.GetArrayElement(0), record.CellX) ||
                    !ReadCell(cell.GetArrayElement(1), record.CellZ))
                {
                    return "cell は絶対値が 2^53 以下の整数 2 つで指定してください。";
                }
            }
            else
            {
                return "op には remove、modify、add のいずれかが必要です。";
            }

            const auto position = object.FindMember("position");
            record.bHasPosition = position.IsValid();
            if (record.bHasPosition)
            {
                const auto x = position.GetArrayElement(0);
                const auto z = position.GetArrayElement(1);
                if (position.GetArraySize() != 2 || !x.IsNumber() || !z.IsNumber())
                {
                    return "position は数値 2 つで指定してください。";
                }
                record.PositionX = x.AsNumber();
                record.PositionZ = z.AsNumber();
            }
            if (!ReadOptional(object, "height_offset_m", record.bHasHeightOffset, record.HeightOffsetMeters) ||
                !ReadOptional(object, "yaw_deg", record.bHasYaw, record.YawDegrees) ||
                !ReadOptional(object, "scale", record.bHasScale, record.Scale))
            {
                return "height_offset_m、yaw_deg、scale には数値が必要です。";
            }
            return RecordError(record);
        }

        bool ReadGroup(JsonValue group, size_t index, ScatterEditSet& set, AnsiString& error)
        {
            ScatterEditRecord defaults;
            if (!ReadText(group.FindMember("name"), defaults.Species))
            {
                error = "species の " + Decimal(index + 1) + " 件目には空でない種の名前が必要です。";
                return false;
            }
            const auto records = group.FindMember("records");
            const auto spacing = group.FindMember("min_spacing_m");
            if (const char* reason = KeyError(group, {"name", "seed", "min_spacing_m", "records"}))
            {
                error = "種「" + defaults.Species + "」で、" + reason;
                return false;
            }
            if (!ReadSeed(group.FindMember("seed"), defaults.Seed))
            {
                error = "種「" + defaults.Species + "」の seed は uint64 の 10 進文字列か 0～2^53 の整数で指定してください。";
                return false;
            }
            if (!spacing.IsNumber() || !IsPositiveFloat(spacing.AsNumber()))
            {
                error = "種「" + defaults.Species + "」の min_spacing_m は float に変換しても正の有限値になる数で指定してください。";
                return false;
            }
            defaults.MinSpacingMeters = static_cast<float>(spacing.AsNumber());
            if (!records.IsArray())
            {
                error = "種「" + defaults.Species + "」には records の配列が必要です。";
                return false;
            }
            for (size_t i = 0; i < records.GetArraySize(); ++i)
            {
                ScatterEditRecord record = defaults;
                if (const char* reason = ReadRecord(records.GetArrayElement(i), record))
                {
                    error = "species の " + Decimal(index + 1) + " 件目、" + RecordLocation(defaults.Species, i) + reason;
                    return false;
                }
                set.Records.push_back(std::move(record));
            }
            return true;
        }

        void WriteRecord(JsonWriter& writer, const ScatterEditRecord& record)
        {
            writer.BeginObject();
            if (record.Operation == ScatterEditOperation::Add)
            {
                writer.WriteString("op", "add");
                writer.WriteString("name", record.Name);
            }
            else
            {
                writer.WriteString("op", record.Operation == ScatterEditOperation::Remove ? "remove" : "modify");
                // ±2^53 以内は double で正確に表せ、17 桁の出力で指数や小数点が付かない。
                writer.BeginArray("cell");
                writer.WriteNumberElement(static_cast<double>(record.CellX));
                writer.WriteNumberElement(static_cast<double>(record.CellZ));
                writer.EndArray();
            }
            if (record.bHasPosition)
            {
                writer.BeginArray("position");
                writer.WriteNumberElement(record.PositionX);
                writer.WriteNumberElement(record.PositionZ);
                writer.EndArray();
            }
            if (record.bHasHeightOffset)
            {
                writer.WriteNumber("height_offset_m", record.HeightOffsetMeters);
            }
            if (record.bHasYaw)
            {
                writer.WriteNumber("yaw_deg", record.YawDegrees);
            }
            if (record.bHasScale)
            {
                writer.WriteNumber("scale", record.Scale);
            }
            writer.EndObject();
        }
    } // namespace

    bool ValidateScatterEdits(const ScatterEditSet& set, AnsiString& error)
    {
        ScatterEditSet copy;
        return PrepareCopy(set, copy, error);
    }

    bool ParseScatterEdits(Span<const uint8_t> utf8Bytes, ScatterEditSet& out, AnsiString& error)
    {
        out.Records.clear();
        error.clear();
        if (utf8Bytes.size() >= 3 && utf8Bytes[0] == 0xef && utf8Bytes[1] == 0xbb && utf8Bytes[2] == 0xbf)
        {
            utf8Bytes = utf8Bytes.subspan(3);
        }
        JsonDocument document;
        if (!ParseDocument(utf8Bytes, document))
        {
            error = "散布の修正を UTF-8 の JSON として読み取れません。";
            return false;
        }
        const auto root = document.GetRoot();
        if (const char* reason = KeyError(root, {"version", "species"}))
        {
            error = reason;
            return false;
        }
        const auto version = root.FindMember("version");
        const auto species = root.FindMember("species");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 0 || !species.IsArray())
        {
            error = "散布の修正には version に整数 0、species に配列を指定してください。";
            return false;
        }
        ScatterEditSet parsed;
        for (size_t i = 0; i < species.GetArraySize(); ++i)
        {
            if (!ReadGroup(species.GetArrayElement(i), i, parsed, error))
            {
                return false;
            }
        }
        if (!SortAndCheckIds(parsed, error))
        {
            return false;
        }
        out = std::move(parsed);
        return true;
    }

    bool SerializeScatterEdits(const ScatterEditSet& set, VariableArray<uint8_t>& outUtf8, AnsiString& error)
    {
        outUtf8.clear();
        ScatterEditSet copy;
        if (!PrepareCopy(set, copy, error))
        {
            return false;
        }
        // 追加名の重複を全体で確かめた後、保存時だけ種の設定を優先する。
        auto& records = copy.Records;
        std::sort(records.begin(), records.end(), [](const auto& a, const auto& b)
        {
            const int group = CompareGroup(a, b);
            return group != 0 ? group < 0 : CompareScatterEditId(a, b) < 0;
        });

        JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteInt64("version", 0);
        writer.BeginArray("species");
        for (size_t i = 0; i < records.size();)
        {
            const auto& group = records[i];
            writer.BeginObject();
            writer.WriteString("name", group.Species);
            writer.WriteString("seed", Decimal(group.Seed));
            writer.WriteNumber("min_spacing_m", group.MinSpacingMeters);
            writer.BeginArray("records");
            do
            {
                WriteRecord(writer, records[i++]);
            } while (i < records.size() && CompareGroup(group, records[i]) == 0);
            writer.EndArray();
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();
        if (!writer.IsComplete())
        {
            error = "散布の修正を JSON に書き出せません。";
            return false;
        }
        const auto text = writer.ToString();
        const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
        outUtf8.assign(bytes, bytes + text.size());
        outUtf8.push_back('\n');
        return true;
    }
} // namespace NorvesLib::Core::Scatter

// 焼いた散布の個体を元のセルか追加名で識別し、修正の一覧だけを編集する。
#include "Gameplay/Level/ScatterEditSession.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/Set.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Scatter/ScatterCell.h"
#include "Core/Public/Scatter/ScatterSystem.h"
#include "Core/Public/Text/JsonDocument.h"

#include <charconv>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <utility>

namespace Game::LevelEdit
{
    namespace Core = NorvesLib::Core;
    namespace Platform = Core::Platform;
    namespace Scatter = Core::Scatter;
    using Core::Asset::CookedScatterData;
    using Core::Container::AnsiString;
    using Core::Container::VariableArray;
    using Scatter::ScatterEditOperation;
    using Scatter::ScatterEditRecord;

    namespace
    {
        constexpr const char* RemovedAddition = "追加の記録は削除済みです。焼き直すと個体が消えます。";
        constexpr const char* SettingsMismatch = "現在の設定と合わない記録です。取り消しだけできます。";
        constexpr size_t RecordSize = Core::Asset::CookedScatterFormatV0::InstanceRecordSize;

        bool ReadEditsFile(const AnsiString& path, bool& bExists, VariableArray<uint8_t>& bytes, AnsiString& message)
        {
            const auto result = Platform::ReadFileBytes(path, bytes);
            bExists = result.bSuccess;
            if (!bExists && result.Kind != Platform::FileErrorKind::NotFound)
            {
                message = "散布の修正ファイルを読み込めません。";
                return false;
            }
            return true;
        }

        bool ReadSpec(const AnsiString& path, Core::JsonDocument& document, AnsiString& message)
        {
            constexpr size_t SuffixLength = sizeof(".edits.json") - 1;
            if (path.size() <= SuffixLength || path.substr(path.size() - SuffixLength) != ".edits.json")
            {
                message = "修正ファイルの名前は .edits.json で終わる必要があります。";
                return false;
            }

            const auto base = path.substr(0, path.size() - SuffixLength);
            for (const char* suffix : {".scatter.json", ".json", ""})
            {
                const auto specPath = base + suffix;
                VariableArray<uint8_t> bytes;
                const auto result = Platform::ReadFileBytes(specPath, bytes);
                if (result.Kind == Platform::FileErrorKind::NotFound)
                {
                    continue;
                }
                if (!result.bSuccess)
                {
                    message = "散布のスペックを読み込めません。 " + specPath;
                    return false;
                }
                Core::Container::Span<const uint8_t> json = bytes;
                if (json.size() >= 3 && json[0] == 0xef && json[1] == 0xbb && json[2] == 0xbf)
                {
                    json = json.subspan(3);
                }
                if (!Core::JsonDocument::TryParseUtf8(json, document))
                {
                    message = "散布のスペックを UTF-8 の JSON として読み取れません。 " + specPath;
                    return false;
                }
                return true;
            }
            message = "修正ファイルと同じフォルダに散布のスペックがありません。";
            return false;
        }

        bool ReadRuleSpacing(Core::JsonValue rule, double& spacing)
        {
            const auto minimum = rule.FindMember("min_spacing_m");
            const double value = minimum.IsValid() ? minimum.AsNumber(-1) : 0.0;
            const double radius = rule.FindMember("mesh_radius_m").AsNumber(-1);
            const auto range = rule.FindMember("scale_range");
            const double lower = range.GetArrayElement(0).AsNumber();
            const double upper = range.GetArrayElement(1).AsNumber();
            constexpr double Max = (std::numeric_limits<float>::max)();
            if (value < 0 || value > Max || radius < 0 || radius > Max || range.GetArraySize() != 2 ||
                lower < (std::numeric_limits<float>::min)() || upper < lower || upper > Max)
            {
                return false;
            }
            spacing = Scatter::ResolveScatterMinSpacing(value, radius, upper);
            return true;
        }

        bool ReadMinSpacings(const AnsiString& path, const CookedScatterData& data,
                             VariableArray<double>& spacings, AnsiString& message)
        {
            Core::JsonDocument document;
            if (!ReadSpec(path, document, message))
            {
                return false;
            }
            const auto root = document.GetRoot();
            const auto rules = root.FindMember("species");
            if (root.FindMember("kind").AsString() == "placement")
            {
                message = "配置の一覧から焼いた散布です。一覧を直接直してください。";
                return false;
            }
            if (root.FindMember("version").AsNumber(-1) != 0 || !rules.IsArray() ||
                rules.GetArraySize() > Core::Asset::CookedScatterFormatV0::MaxSpeciesCount)
            {
                message = "散布のスペックの version と species を確認してください。";
                return false;
            }

            // 種の並び順や、手で拡大して広がった種表の上限に依存しない。
            for (const auto& species : data.Species)
            {
                double spacing = 0.0;
                bool bFound = false;
                for (size_t i = 0; i < rules.GetArraySize(); ++i)
                {
                    const auto rule = rules.GetArrayElement(i);
                    if (rule.FindMember("name").AsString() != species.Name)
                    {
                        continue;
                    }
                    if (bFound)
                    {
                        message = "スペックの種「" + species.Name + "」が重複しています。";
                        return false;
                    }
                    if (!ReadRuleSpacing(rule, spacing))
                    {
                        message = "スペックの種「" + species.Name + "」の間隔、半径、拡大率を確認してください。";
                        return false;
                    }
                    bFound = true;
                }
                if (!bFound || static_cast<float>(spacing) != species.MinSpacingMeters)
                {
                    message = "種「" + species.Name + "」がスペックと一致しません。焼き直してから開いてください。";
                    return false;
                }
                spacings.push_back(spacing);
            }
            return true;
        }

        bool IsRuleBased(const CookedScatterData& data, const VariableArray<double>& spacings)
        {
            uint32_t checked = 0;
            for (uint32_t chunk = 0; chunk < data.Chunks.size(); ++chunk)
            {
                for (uint32_t species = 0; species < data.Species.size(); ++species)
                {
                    const auto count = data.GetInstances(chunk, species).size() / RecordSize;
                    for (size_t local = 0; local < count; ++local)
                    {
                        const auto& range = data.SpeciesRanges[chunk * data.Species.size() + species];
                        if (data.FindEditedInstance(range.Offset + local))
                        {
                            continue;
                        }
                        int64_t x, z;
                        if (Scatter::FindScatterCell(data, chunk, species, static_cast<uint32_t>(local), x, z, spacings[species]))
                        {
                            return true;
                        }
                        if (++checked == 16)
                        {
                            return false;
                        }
                    }
                }
            }
            // 個体がない場合と、すべての個体に修正の表がある場合は逆算の対象がない。
            return checked == 0;
        }

        ScatterEditRecord MakeId(const CookedScatterData& data, uint32_t species, double spacing)
        {
            ScatterEditRecord id;
            id.Species = data.Species[species].Name;
            id.Seed = data.Seed;
            id.MinSpacingMeters = spacing;
            return id;
        }

        struct Candidate
        {
            Scatter::ScatterInstanceId Id;
            uint32_t Species = 0;
            uint32_t Local = 0;
            Core::Asset::ScatterInstanceValue Value;
        };

        bool DecodeCandidate(const CookedScatterData& data, const Scatter::ScatterQueryHit& hit, Candidate& out)
        {
            // Index はチャンク内で種を連結した番号。前の種の件数を引いて種内の番号に戻す。
            const size_t first = hit.Id.Chunk * data.Species.size();
            uint64_t local = hit.Id.Index;
            for (uint32_t species = 0; species < hit.Species; ++species)
            {
                local -= data.SpeciesRanges[first + species].Count;
            }
            const auto bytes = data.GetInstances(hit.Id.Chunk, hit.Species);
            Core::Asset::InstanceRecord16 record;
            if (local >= bytes.size() / RecordSize ||
                !Core::Asset::ReadScatterInstance(bytes.subspan(local * RecordSize, RecordSize), record) ||
                !Core::Asset::DecodeScatterInstance(record, data.Chunks[hit.Id.Chunk], data.Species[hit.Species],
                                                   data.ChunkSizeMeters, data.OriginX, data.OriginZ, out.Value))
            {
                return false;
            }
            out.Id = hit.Id;
            out.Species = hit.Species;
            out.Local = static_cast<uint32_t>(local);
            return true;
        }

        bool ResolveId(const CookedScatterData& data, const Candidate& candidate, double spacing, ScatterEditRecord& id)
        {
            const uint32_t chunk = candidate.Id.Chunk;
            const auto& range = data.SpeciesRanges[chunk * data.Species.size() + candidate.Species];
            id = MakeId(data, candidate.Species, spacing);
            // Offset は個体配列の先頭から数えた個数。移動後の位置から元のセルを推測しない。
            if (const auto* edited = data.FindEditedInstance(range.Offset + candidate.Local))
            {
                if (edited->Name.empty())
                {
                    id.CellX = edited->CellX;
                    id.CellZ = edited->CellZ;
                }
                else
                {
                    id.Operation = ScatterEditOperation::Add;
                    id.Name = edited->Name;
                }
                return true;
            }
            return Scatter::FindScatterCell(data, chunk, candidate.Species, candidate.Local, id.CellX, id.CellZ, spacing);
        }

        AnsiString NextName(const CookedScatterData& data, const Scatter::ScatterEditSet& edits)
        {
            // 記録を消しても焼き直すまでは同名の個体が見える。
            Core::Container::Set<Core::Container::AnsiStringView> used;
            const auto collect = [&](const auto& entries)
            {
                for (const auto& entry : entries)
                {
                    if (!entry.Name.empty())
                    {
                        used.emplace(entry.Name);
                    }
                }
            };
            collect(edits.Records);
            collect(data.EditedInstances);
            for (size_t number = 1; ; ++number)
            {
                char digits[32];
                const auto result = std::to_chars(digits, digits + sizeof(digits), number);
                AnsiString name = "add_";
                name.append(digits, static_cast<size_t>(result.ptr - digits));
                if (!used.contains(name))
                {
                    return name;
                }
            }
        }
    } // namespace

    bool ScatterEditSession::Bind(const System& system, const Text& scatterName, const Text& path,
                                  Text& message, bool bDiscardUnsaved)
    {
        if (m_bDirty && !bDiscardUnsaved)
        {
            message = "未保存の修正があります。保存するか、破棄を指定してください。";
            return false;
        }
        ScatterEditSession next;
        next.m_pSystem = &system;
        next.m_Handle = system.FindScatter(scatterName);
        next.m_Data = system.GetData(next.m_Handle);
        if (!Core::Container::IsValid(next.m_Data))
        {
            message = "指定した散布が読み込まれていません。";
            return false;
        }
        if (path.empty() || Platform::GetAbsolutePath(path, next.m_Path) != 0)
        {
            message = "修正ファイルの場所を確認してください。";
            return false;
        }
        if (!ReadMinSpacings(next.m_Path, *next.m_Data, next.m_MinSpacings, message))
        {
            return false;
        }
        if (!IsRuleBased(*next.m_Data, next.m_MinSpacings))
        {
            message = "配置の一覧から焼いた散布です。一覧を直接直してください。";
            return false;
        }
        if (!ReadEditsFile(next.m_Path, next.m_bFileExisted, next.m_SavedBytes, message) ||
            (next.m_bFileExisted && !Scatter::ParseScatterEdits(next.m_SavedBytes, next.m_Edits, message)))
        {
            return false;
        }
        next.m_ScatterName = scatterName;
        for (const auto& species : next.m_Data->Species)
        {
            next.m_SpeciesNames.push_back(species.Name);
        }
        *this = std::move(next);
        message = m_bFileExisted ? "散布の修正を読み込みました。" : "空の修正一覧で始めます。";
        return true;
    }

    bool ScatterEditSession::CheckBinding(Text& message) const
    {
        if (!m_pSystem || !Core::Container::IsValid(m_Data))
        {
            message = "散布を結び付けてください。";
            return false;
        }
        if (m_pSystem->FindScatter(m_ScatterName) != m_Handle || m_pSystem->GetData(m_Handle) != m_Data)
        {
            message = "散布が外れたか、データが替わりました。結び付け直してください。";
            return false;
        }
        message = "散布は結び付いています。";
        return true;
    }

    bool ScatterEditSession::MatchesSettings(const Record& record) const
    {
        for (size_t i = 0; i < m_SpeciesNames.size(); ++i)
        {
            if (m_SpeciesNames[i] == record.Species)
            {
                return m_Data->Seed == record.Seed && m_MinSpacings[i] == record.MinSpacingMeters;
            }
        }
        return false;
    }

    void ScatterEditSession::SelectId(const Record& id, const ScatterEditInstance* instance)
    {
        // 変更欄は一覧だけに持ち、取り消した欄が後の操作で復活しないようにする。
        m_SelectedId = {};
        m_SelectedId.Species = id.Species;
        m_SelectedId.Seed = id.Seed;
        m_SelectedId.MinSpacingMeters = id.MinSpacingMeters;
        m_SelectedId.CellX = id.CellX;
        m_SelectedId.CellZ = id.CellZ;
        if (id.Operation == ScatterEditOperation::Add)
        {
            m_SelectedId.Operation = ScatterEditOperation::Add;
            m_SelectedId.Name = id.Name;
        }
        m_bHasSelection = true;
        m_bHasInstance = instance != nullptr;
        m_Instance = instance ? *instance : ScatterEditInstance{};
    }

    bool ScatterEditSession::SelectInstance(const NorvesLib::Math::Vector3& point, float radius, Text& message)
    {
        if (!CheckBinding(message))
        {
            return false;
        }
        if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z) ||
            !std::isfinite(radius) || radius < 0.0f)
        {
            message = "選ぶ位置と半径を確認してください。";
            return false;
        }

        Candidate best;
        double bestDistanceSquared = 0.0;
        Scatter::ScatterQueryFilter filter;
        filter.Scatter = m_Handle;
        m_pSystem->ForEachInstanceInRadius(point, radius, filter, [&](const Scatter::ScatterQueryHit& hit)
        {
            // 照会結果の位置は float なので、距離の比較には元の精度で復号した位置を使う。
            Candidate candidate;
            if (!DecodeCandidate(*m_Data, hit, candidate))
            {
                return;
            }
            const double dx = candidate.Value.PositionX - point.x;
            const double dz = candidate.Value.PositionZ - point.z;
            const double distanceSquared = dx * dx + dz * dz;
            const bool bEarlier = hit.Id.Chunk < best.Id.Chunk ||
                                  (hit.Id.Chunk == best.Id.Chunk && hit.Id.Index < best.Id.Index);
            if (best.Id.Scatter == Scatter::kInvalidScatterHandle || distanceSquared < bestDistanceSquared ||
                (distanceSquared == bestDistanceSquared && bEarlier))
            {
                best = candidate;
                bestDistanceSquared = distanceSquared;
            }
        });
        if (best.Id.Scatter == Scatter::kInvalidScatterHandle)
        {
            message = "範囲内に選べる個体がありません。";
            return false;
        }
        Record id;
        if (!ResolveId(*m_Data, best, m_MinSpacings[best.Species], id))
        {
            message = "最も近い個体の元のセルを特定できません。";
            return false;
        }
        const auto& value = best.Value;
        const ScatterEditInstance instance{value.PositionX, value.PositionY, value.PositionZ,
                                           value.YawRadians * (180.0 / std::numbers::pi), value.Scale};
        SelectId(id, &instance);
        const auto* record = Scatter::FindScatterEdit(m_Edits, id);
        if (record && !MatchesSettings(*record))
        {
            message = SettingsMismatch;
        }
        else
        {
            message = !record && id.Operation == ScatterEditOperation::Add ? RemovedAddition : "個体を選びました。";
        }
        return true;
    }

    bool ScatterEditSession::SelectRecord(size_t index, Text& message)
    {
        if (!CheckBinding(message))
        {
            return false;
        }
        const auto* record = GetRecord(index);
        if (!record)
        {
            message = "指定した番号の記録がありません。";
            return false;
        }
        SelectId(*record, nullptr);
        message = MatchesSettings(*record) ? "記録を選びました。" : SettingsMismatch;
        return true;
    }

    bool ScatterEditSession::GetSelection(ScatterEditSelection& out, Text& message) const
    {
        if (!CheckBinding(message))
        {
            return false;
        }
        if (!m_bHasSelection)
        {
            message = "個体か記録を選んでください。";
            return false;
        }
        out = {};
        out.Id = Scatter::FormatScatterEditId(m_SelectedId);
        out.Species = m_SelectedId.Species;
        out.bHasInstance = m_bHasInstance;
        out.Instance = m_Instance;
        const auto* record = Scatter::FindScatterEdit(m_Edits, m_SelectedId);
        if (record)
        {
            out.bHasRecord = true;
            out.Record = *record;
        }
        out.bMatchesSettings = MatchesSettings(record ? *record : m_SelectedId);
        if (!record && m_SelectedId.Operation == ScatterEditOperation::Add)
        {
            message = RemovedAddition;
        }
        else
        {
            message = out.bMatchesSettings ? "選択中の情報を取得しました。" : SettingsMismatch;
        }
        return true;
    }

    bool ScatterEditSession::SetPosition(double x, double z, Text& message)
    {
        return Apply(Change::Position, message, x, z);
    }

    bool ScatterEditSession::SetHeightOffset(double meters, Text& message)
    {
        return Apply(Change::HeightOffset, message, meters);
    }

    bool ScatterEditSession::SetYawDegrees(double degrees, Text& message)
    {
        return Apply(Change::Yaw, message, degrees);
    }

    bool ScatterEditSession::SetScale(double scale, Text& message)
    {
        return Apply(Change::Scale, message, scale);
    }

    bool ScatterEditSession::Remove(Text& message)
    {
        return Apply(Change::Remove, message);
    }

    bool ScatterEditSession::CancelEdit(Text& message)
    {
        return Apply(Change::Cancel, message);
    }

    bool ScatterEditSession::CommitEdits(EditSet&& edits, Text& message)
    {
        if (!Scatter::ValidateScatterEdits(edits, message))
        {
            return false;
        }
        m_Edits = std::move(edits);
        m_bDirty = true;
        return true;
    }

    bool ScatterEditSession::Apply(Change change, Text& message, double value, double z)
    {
        if (!CheckBinding(message))
        {
            return false;
        }
        if (!m_bHasSelection)
        {
            message = "個体か記録を選んでください。";
            return false;
        }
        const auto* current = Scatter::FindScatterEdit(m_Edits, m_SelectedId);
        const bool bAdded = m_SelectedId.Operation == ScatterEditOperation::Add;
        if (!current && bAdded)
        {
            message = RemovedAddition;
            return false;
        }
        if (!current && change == Change::Cancel)
        {
            message = "取り消す記録がありません。";
            return false;
        }
        if (current && change != Change::Cancel && !MatchesSettings(*current))
        {
            message = SettingsMismatch;
            return false;
        }

        EditSet next = m_Edits;
        const bool bErase = change == Change::Cancel || (change == Change::Remove && bAdded);
        const auto index = current ? current - m_Edits.Records.data() : 0;
        if (bErase)
        {
            next.Records.erase(next.Records.begin() + index);
        }
        else
        {
            auto& record = current ? next.Records[index] : next.Records.emplace_back(m_SelectedId);
            if (!bAdded)
            {
                record.Operation = ScatterEditOperation::Modify;
            }
            switch (change)
            {
            case Change::Position:
                record.bHasPosition = true;
                record.PositionX = value;
                record.PositionZ = z;
                break;
            case Change::HeightOffset:
                record.bHasHeightOffset = true;
                record.HeightOffsetMeters = value;
                break;
            case Change::Yaw:
                record.bHasYaw = true;
                record.YawDegrees = value;
                break;
            case Change::Scale:
                record.bHasScale = true;
                record.Scale = value;
                break;
            case Change::Remove:
                // 自動配置の ID だけに戻し、以前の変更欄も消す。
                record = m_SelectedId;
                break;
            case Change::Cancel:
                break;
            }
        }

        if (!CommitEdits(std::move(next), message))
        {
            return false;
        }
        if (bErase && !m_bHasInstance)
        {
            m_bHasSelection = false;
        }
        message = bErase ? "修正を取り消しました。" : "修正を記録しました。";
        return true;
    }

    bool ScatterEditSession::Add(uint32_t speciesIndex, const Text& name, double x, double z,
                                 double yawDegrees, double scale, Text& message)
    {
        if (!CheckBinding(message))
        {
            return false;
        }
        if (speciesIndex >= m_Data->Species.size())
        {
            message = "指定した番号の種がありません。";
            return false;
        }
        EditSet next = m_Edits;
        auto& record = next.Records.emplace_back(MakeId(*m_Data, speciesIndex, m_MinSpacings[speciesIndex]));
        record.Operation = ScatterEditOperation::Add;
        record.Name = name.empty() ? NextName(*m_Data, m_Edits) : name;
        record.bHasPosition = true;
        record.PositionX = x;
        record.PositionZ = z;
        record.bHasYaw = true;
        record.YawDegrees = yawDegrees;
        record.bHasScale = true;
        record.Scale = scale;
        if (!CommitEdits(std::move(next), message))
        {
            return false;
        }
        SelectId(m_Edits.Records.back(), nullptr);
        message = "追加を記録しました。";
        return true;
    }

    bool ScatterEditSession::TryGetMarkOrigin(const Record& record, NorvesLib::Math::Vector3& out) const
    {
        if (!Core::Container::IsValid(m_Data) || !MatchesSettings(record))
        {
            return false;
        }
        if (record.Operation == ScatterEditOperation::Add)
        {
            out = NorvesLib::Math::Vector3(static_cast<float>(record.PositionX), 0.0f, static_cast<float>(record.PositionZ));
            return true;
        }
        const auto random = Scatter::EvaluateScatterCellRandom(record.Seed, Scatter::ScatterSpeciesKey(record.Species),
                                                               record.CellX, record.CellZ);
        const double size = Scatter::ResolveScatterCellSize(record.MinSpacingMeters);
        const double x = Scatter::ScatterCellPosition(m_Data->OriginX, record.CellX, random.JitterX, size);
        const double z = Scatter::ScatterCellPosition(m_Data->OriginZ, record.CellZ, random.JitterZ, size);
        out = NorvesLib::Math::Vector3(static_cast<float>(x), 0.0f, static_cast<float>(z));
        return true;
    }

    bool ScatterEditSession::Save(Text& message)
    {
        if (m_Path.empty())
        {
            message = "記録を開いてから保存してください。";
            return false;
        }
        if (!Platform::DirectoryExists(Platform::GetParentPath(m_Path)))
        {
            message = "保存先の親フォルダが見つかりません。";
            return false;
        }
        VariableArray<uint8_t> bytes;
        if (!Scatter::SerializeScatterEdits(m_Edits, bytes, message))
        {
            return false;
        }

        // JSON の意味が同じでも、改行などが変わっていれば上書きしない。
        bool bExists = false;
        VariableArray<uint8_t> disk;
        if (!ReadEditsFile(m_Path, bExists, disk, message))
        {
            return false;
        }
        if (bExists != m_bFileExisted || disk != m_SavedBytes)
        {
            message = "修正ファイルがほかで変更されたため、保存しませんでした。";
            return false;
        }
        if (!bExists && m_Edits.Records.empty())
        {
            m_bDirty = false;
            message = "修正がないためファイルは作りませんでした。";
            return true;
        }
        if (!Platform::WriteFileAtomic(m_Path, bytes, false).bSuccess)
        {
            message = "散布の修正ファイルを保存できません。";
            return false;
        }
        m_bFileExisted = true;
        m_SavedBytes = std::move(bytes);
        m_bDirty = false;
        message = "修正を保存しました。焼き直すと反映されます。";
        return true;
    }

    bool ScatterEditSession::HasUnsavedChanges() const
    {
        return m_bDirty;
    }

    const ScatterEditSession::Text& ScatterEditSession::GetScatterName() const
    {
        return m_ScatterName;
    }

    Core::Container::Span<const AnsiString> ScatterEditSession::GetSpeciesNames() const
    {
        return m_SpeciesNames;
    }

    size_t ScatterEditSession::GetRecordCount() const
    {
        return m_Edits.Records.size();
    }

    const ScatterEditRecord* ScatterEditSession::GetRecord(size_t index) const
    {
        return index < m_Edits.Records.size() ? &m_Edits.Records[index] : nullptr;
    }
} // namespace Game::LevelEdit

#endif // NORVES_BUILD_DEVELOPMENT

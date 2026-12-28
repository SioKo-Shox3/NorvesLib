#if defined(NORVES_ENABLE_IMGUI)
#include "PoseModifierDebugView.h"
#include "Core/Public/Animation/SkeletonResource.h"
#include "Core/Public/Debug/DebugVisFlags.h"
#include "Core/Public/Rendering/DebugDrawQueue.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Math/MatrixUtils.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Text/JsonWriter.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Platform/PlatformFile.h"
#endif
#include <algorithm>
#include <cmath>
#include "imgui.h"

namespace Game::Debug
{
    using namespace NorvesLib::Core;
    namespace A = NorvesLib::Core::Animation;
    namespace C = NorvesLib::Core::Container;
    namespace P = NorvesLib::Core::Animation::Procedural;
    namespace M = NorvesLib::Math;
    namespace
    {
        constexpr size_t kMaxProbes = 32;
        C::String MemberPath(const C::String& base, const C::String& member)
        {
            return base.empty() ? member : base + "." + member;
        }
        C::String ElementPath(const C::String& base, size_t index)
        {
            auto result = base + "[";
            char digits[3 * sizeof(size_t)];
            size_t count = 0;
            do
            {
                digits[count++] = char('0' + index % 10);
                index /= 10;
            } while (index);
            while (count)
            {
                result.push_back(digits[--count]);
            }
            return result + "]";
        }
        struct JsonEdit
        {
            C::String Path;
            double Number;
            bool bBoolean = false;
        };
        // 変更した数値と有効フラグを一度に差し替え、ほかの値と配列順を保って複写する。
        void CopyJson(JsonWriter& writer, JsonValue value, const char* key, const C::String& path,
                      C::Span<const JsonEdit> edits)
        {
            for (const auto& edit : edits)
            {
                if (path != edit.Path)
                    continue;
                const double number = edit.Number;
                if (edit.bBoolean)
                {
                    writer.WriteBool(key, number != 0);
                }
                else if (key)
                {
                    writer.WriteNumber(key, number);
                }
                else
                {
                    writer.WriteNumberElement(number);
                }
                return;
            }
            if (value.IsObject())
            {
                if (key)
                {
                    writer.BeginObject(key);
                }
                else
                {
                    writer.BeginObject();
                }
                for (size_t i = 0; i < value.GetObjectSize(); ++i)
                {
                    const auto& name = value.GetMemberName(i);
                    CopyJson(writer, value.GetMemberValue(i), name.c_str(), MemberPath(path, name), edits);
                }
                // weight は省略できるため、固定重みの初回操作では追加する。
                if (edits.size() == 1 && !value.HasMember("weight") && MemberPath(path, "weight") == edits[0].Path)
                {
                    writer.WriteNumber("weight", edits[0].Number);
                }
                writer.EndObject();
            }
            else if (value.IsArray())
            {
                if (key)
                {
                    writer.BeginArray(key);
                }
                else
                {
                    writer.BeginArray();
                }
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    CopyJson(writer, value.GetArrayElement(i), nullptr, ElementPath(path, i), edits);
                }
                writer.EndArray();
            }
            else if (value.IsString())
            {
                if (key)
                {
                    writer.WriteString(key, value.AsString());
                }
                else
                {
                    writer.WriteStringElement(value.AsString());
                }
            }
            else if (value.IsNumber())
            {
                if (key)
                {
                    writer.WriteNumber(key, value.AsNumber());
                }
                else
                {
                    writer.WriteNumberElement(value.AsNumber());
                }
            }
            else if (value.IsBoolean())
            {
                if (key)
                {
                    writer.WriteBool(key, value.AsBool());
                }
                else
                {
                    writer.WriteBoolElement(value.AsBool());
                }
            }
            else if (key)
            {
                writer.WriteNull(key);
            }
            else
            {
                writer.WriteNullElement();
            }
        }
        template <typename Fields>
        void CollectNumbers(JsonValue value, const C::String& path, Fields& fields)
        {
            if (value.IsNumber())
            {
                fields.push_back({path, value.AsNumber(), value.AsNumber()});
            }
            else if (value.IsObject())
            {
                for (size_t i = 0; i < value.GetObjectSize(); ++i)
                {
                    CollectNumbers(value.GetMemberValue(i), MemberPath(path, value.GetMemberName(i)), fields);
                }
            }
            else if (value.IsArray())
            {
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    CollectNumbers(value.GetArrayElement(i), ElementPath(path, i), fields);
                }
            }
        }
        bool JointPosition(Component::SkinnedMeshComponent& mesh, int32_t joint, M::Vector3& out)
        {
            M::Matrix4x4 matrix;
            if (joint < 0 || !mesh.TryGetJointWorldMatrix(uint32_t(joint), matrix))
            {
                return false;
            }
            out = matrix.GetTranslationRow();
            return true;
        }
        const char* ErrorText(P::PoseModifierConfigError error)
        {
            switch (error)
            {
            case P::PoseModifierConfigError::None: return "なし";
            case P::PoseModifierConfigError::InvalidJson: return "JSON の構文が不正です";
            case P::PoseModifierConfigError::UnsupportedVersion: return "未対応の版です";
            case P::PoseModifierConfigError::MissingKey: return "必要なキーがありません";
            case P::PoseModifierConfigError::UnknownKey: return "未知のキーです";
            case P::PoseModifierConfigError::DuplicateKey: return "キーが重複しています";
            case P::PoseModifierConfigError::TypeMismatch: return "値の型が違います";
            case P::PoseModifierConfigError::OutOfRange: return "値が範囲外です";
            case P::PoseModifierConfigError::UnknownType: return "未知の補正型です";
            case P::PoseModifierConfigError::UnknownJoint: return "関節が見つかりません";
            case P::PoseModifierConfigError::UnknownParam: return "浮動小数のパラメーターが見つかりません";
            case P::PoseModifierConfigError::InvalidCurve: return "重みの曲線が不正です";
            case P::PoseModifierConfigError::NoSkeleton: return "骨格がありません";
            case P::PoseModifierConfigError::Busy: return "補正を適用中です";
            case P::PoseModifierConfigError::FileReadFailed: return "ファイルを読めません";
            default: return "補正を生成できません";
            }
        }
        const char* GroundStatusText(A::EGroundQueryStatus status)
        {
            switch (status)
            {
            case A::EGroundQueryStatus::Hit:
                return "当たり";
            case A::EGroundQueryStatus::NoHit:
                return "外れ";
            case A::EGroundQueryStatus::TooSteep:
                return "急斜面";
            case A::EGroundQueryStatus::NotReady:
                return "準備中";
            case A::EGroundQueryStatus::WrongThread:
                return "呼び出しスレッドが不正";
            default:
                return "取得不可";
            }
        }
    } // namespace

    A::EGroundQueryStatus PoseModifierDebugView::RecordingGroundQuery::Query(
        const M::Vector3& origin, float maxDown, A::GroundHit& out) const
    {
        out = {};
        out.Status = Source ? Source->Query(origin, maxDown, out) : A::EGroundQueryStatus::Unavailable;
        if (Probes.size() < kMaxProbes)
        {
            Probes.push_back({origin, maxDown, out});
        }
        return out.Status;
    }
    void PoseModifierDebugView::RecordingGroundQuery::QueryBatch(C::Span<A::GroundProbe> probes) const
    {
        if (Source)
        {
            Source->QueryBatch(probes);
        }
        for (auto& probe : probes)
        {
            if (!Source)
            {
                probe.Result = {};
                probe.Result.Status = A::EGroundQueryStatus::Unavailable;
            }
            if (Probes.size() < kMaxProbes)
            {
                Probes.push_back(probe);
            }
        }
    }
    PoseModifierDebugView::~PoseModifierDebugView()
    {
        Detach();
    }
    Component::AnimatorComponent* PoseModifierDebugView::FindAnimator() const
    {
        auto* entity = m_World ? m_World->FindEntityByObjectId(m_EntityId) : nullptr;
        auto* animator = entity && !entity->IsPendingDestroy() ? entity->GetComponent<Component::AnimatorComponent>() : nullptr;
        return animator && !animator->IsPendingDestroy() ? animator : nullptr;
    }
    void PoseModifierDebugView::RestoreQueries()
    {
        for (const auto& modifier : m_Modifiers)
        {
            if (auto* foot = A::FindFootIKModifier(modifier.get()))
            {
                foot->SetGroundQuery(m_Ground.Source);
            }
        }
    }
    void PoseModifierDebugView::Attach(World& world, uint64_t id, const C::String& json,
                                       const A::IGroundQuery* ground, bool bEnabled, const C::String& path)
    {
        Detach();
        m_World = &world;
        m_EntityId = id;
        m_Ground.Source = ground;
        m_Json = json;
        m_bEnabled = bEnabled;
        // 付けたときは IK の可視化を有効にする（以前の「デバッグ描画」の既定と同じ。窓の切り替えと同じ印）
        GEngine.GetDebugDraw().GetVisFlags().SetEnabled(NorvesLib::Debug::VisFlag::IK, true);
        if (JsonDocument::TryParse(json, m_Document))
        {
            BuildRows();
            if (ApplyJson(json, bEnabled))
            {
#if NORVES_BUILD_DEVELOPMENT
                RegisterTuning(path);
#endif
            }
        }
        else
        {
            m_Report.Error = P::PoseModifierConfigError::InvalidJson;
        }
        NorvesLib::Modules::Gui::RegisterImGuiView(this);
    }
    void PoseModifierDebugView::Detach()
    {
        NorvesLib::Modules::Gui::UnregisterImGuiView(this);
#if NORVES_BUILD_DEVELOPMENT
        if (m_Group)
        {
            if (auto* engine = Engine::GEngine)
            {
                engine->GetTuningRegistry().UnregisterGroup(m_Group);
            }
            m_Group = nullptr;
            m_TuningFields.clear();
        }
#endif
        if (auto* animator = FindAnimator())
        {
            animator->ClearModifiers();
        }
        // 外部に強参照が残っても、終了する場面の問い合わせを借用させない。
        m_Ground.Source = nullptr;
        RestoreQueries();
        m_Modifiers.clear();
        m_Ground.Probes.clear();
        m_World = nullptr;
        m_EntityId = 0;
        m_Json.clear();
        m_Document.Reset();
        m_Rows.clear();
        m_Report = {};
        m_bEnabled = false;
    }
    void PoseModifierDebugView::BuildRows()
    {
        m_Rows.clear();
        Component::AnimatorDebugSnapshot snapshot;
        if (auto* animator = FindAnimator())
        {
            animator->BuildDebugSnapshot(snapshot);
        }
        const auto modifiers = m_Document.GetRoot().FindMember("modifiers");
        for (size_t i = 0; i < modifiers.GetArraySize(); ++i)
        {
            const auto config = modifiers.GetArrayElement(i);
            ModifierRow row;
            row.Type = config.FindMember("type").AsString();
            (void)P::TryGetDefaultPoseModifierOrder(Identity(row.Type), row.Order);
            row.Order = int32_t(config.FindMember("order").AsNumber(row.Order));
            row.bEnabled = config.FindMember("enabled").AsBool(true);
            const auto weight = config.FindMember("weight");
            row.Weight = float(weight.AsNumber(1));
            row.Parameter = weight.FindMember("param").AsString();
            for (const auto& parameter : snapshot.Parameters)
            {
                if (!row.Parameter.empty() && parameter.Name == Identity(row.Parameter) && parameter.Type == A::AnimParamType::Float)
                {
                    row.Weight = std::clamp(parameter.Value.Float, 0.f, 1.f);
                }
            }
            CollectNumbers(config.FindMember("settings"), MemberPath(ElementPath("modifiers", i), "settings"), row.Fields);
            m_Rows.push_back(std::move(row));
        }
    }
    bool PoseModifierDebugView::ParseConfig(const C::String& json, Modifiers& candidate,
                                            P::PoseModifierConfigReport& report) const
    {
        auto* animator = FindAnimator();
        auto* entity = m_World ? m_World->FindEntityByObjectId(m_EntityId) : nullptr;
        auto* mesh = entity ? entity->GetComponent<Component::SkinnedMeshComponent>() : nullptr;
        const auto asset = mesh && !mesh->IsPendingDestroy() ? mesh->GetSkeletalAsset() : nullptr;
        const auto skeleton = asset ? asset->GetSkeleton() : nullptr;
        if (!animator || !skeleton)
        {
            report = {P::PoseModifierConfigError::NoSkeleton, {}};
            return false;
        }
        A::AnimParamSet params;
        const auto graph = animator->GetGraph();
        if (graph && graph->GetData() && !params.Initialize(graph->GetData()->Parameters))
        {
            report = {P::PoseModifierConfigError::CreateFailed, {}};
            return false;
        }
        return P::ParsePoseModifierConfig(json, *skeleton, graph ? &params : nullptr,
                                          P::GetBuiltinPoseModifierTypes(), candidate, report);
    }
    bool PoseModifierDebugView::ApplyJson(const C::String& json, bool bInstall)
    {
        Modifiers candidate;
        JsonDocument document;
        if (!JsonDocument::TryParse(json, document))
        {
            m_Report = {P::PoseModifierConfigError::InvalidJson, {}};
            return false;
        }
        if (!ParseConfig(json, candidate, m_Report))
        {
            return false;
        }
        if (bInstall)
        {
            auto* animator = FindAnimator();
            if (!animator || !animator->ApplyPoseModifiersJson(json, &m_Report))
            {
                return false;
            }
            // 列挙 API がないため、同じ検証済み設定の群を登録して観測用の強参照を保持する。
            // 同一スレッドの非適用中で、非 null・重複なしの群なので AddModifier は成功する。
            animator->ClearModifiers();
            for (const auto& modifier : candidate)
            {
                if (auto* foot = A::FindFootIKModifier(modifier.get()))
                {
                    foot->SetGroundQuery(&m_Ground);
                }
                if (!animator->AddModifier(modifier))
                {
                    animator->ClearModifiers();
                    for (const auto& previous : m_Modifiers)
                    {
                        (void)animator->AddModifier(previous);
                    }
                    m_Report = {P::PoseModifierConfigError::Busy, {}};
                    return false;
                }
            }
        }
        RestoreQueries();
        m_Modifiers = std::move(candidate);
        m_Json = json;
        m_Document = std::move(document);
        m_Ground.Probes.clear();
        m_Report = {};
        return true;
    }
#if NORVES_BUILD_DEVELOPMENT
    PoseModifierDebugView::TuningFields PoseModifierDebugView::CollectTuningFields(JsonValue root)
    {
        struct Setting
        {
            const char* Type;
            const char* Section;
            const char* Selector;
            const char* Member;
            float Min, Max;
            const char* Unit;
            const char* Label;
        };
        constexpr Setting settings[] = {
            {"FootIK", "legs", "name", "sole", 0, .5f, "m", "足裏の厚さ"},
            {"FootIK", "legs", "name", "maxStretch", 1, 1.5f, "倍", "脚の最大伸長率"},
            {"FootIK", "plant", "", "heightThreshold", -.5f, .5f, "m", "足を固定する高さの上限"},
            {"FootIK", "plant", "", "speedThreshold", 0, 10, "m/s", "足を固定する速度の上限"},
            {"FootIK", "plant", "", "liftHeight", 0.001f, 2, "m", "足の固定を解く高さ"},
            {"FootIK", "plant", "", "releaseBlendSeconds", 0, 2, "秒", "足の固定を解く時間"},
            {"FootIK", "body", "", "maxDrop", 0, 2, "m", "胴体を下げる上限"},
            {"FootIK", "body", "", "maxRaise", 0, 2, "m", "胴体を上げる上限"},
            {"FootIK", "body", "", "smoothTime", 0, 5, "秒", "胴体の高さをならす時間"},
            {"Lean", "chain", "joint", "weight", 0, 1, "", "傾きの重み"},
            {"Spine", "", "", "frequency", 0.01f, 16, "倍", "背骨の揺れの周波数倍率"},
            {"Spine", "joints", "joint", "amplitude", -1, 1, "rad", "背骨の揺れの振幅"},
            {"Spine", "joints", "joint", "phaseOffset", -1, 1, "周期", "背骨の揺れの位相差"},
            {"Look", "", "", "maxYawDeg", 0.1f, 180, "度", "視線の左右の上限"},
            {"Look", "", "", "maxPitchDeg", 0.1f, 90, "度", "視線の上下の上限"},
            {"Look", "", "", "halfLife", 0.001f, 2, "秒", "視線の半減期"},
            {"SpringBone", "chains", "name", "stiffness", 0.1f, 10000, "", "ばねの硬さ"},
            {"SpringBone", "chains", "name", "damping", 0, 100, "", "ばねの減衰"},
            {"SpringBone", "chains", "name", "rotationLimitDeg", 0.1f, 180, "度", "ばねの回転上限"},
            {"SpringBone", "", "", "teleportDistance", 0.01f, 1000, "m", "ばねをリセットする移動距離"},
            {"FollowThrough", "", "", "frequencyHz", 0.01f, 30, "Hz", "追従の周波数"},
            {"FollowThrough", "", "", "dampingRatio", 0.01f, 1, "", "追従の減衰比"},
            {"FollowThrough", "", "", "strength", 0, 1, "", "追従の強さ"},
        };
        TuningFields fields;
        const auto modifiers = root.FindMember("modifiers");
        for (size_t i = 0; i < modifiers.GetArraySize(); ++i)
        {
            const auto modifier = modifiers.GetArrayElement(i);
            const auto& type = modifier.FindMember("type").AsString();
            size_t matches = 0;
            for (size_t j = 0; j < modifiers.GetArraySize(); ++j)
                matches += modifiers.GetArrayElement(j).FindMember("type").AsString() == type;
            if (matches != 1)
                continue;

            // 保存先は名前で指定する。画面内で JSON を複写するときは現在の添字を使う。
            const auto baseKey = "modifiers" + NorvesLib::Debug::TuningGroup::MakeSelector("type", type) + ".settings";
            const auto basePath = ElementPath("modifiers", i) + ".settings";
            for (const auto& setting : settings)
            {
                if (type != setting.Type)
                    continue;
                auto section = modifier.FindMember("settings");
                auto key = baseKey;
                auto path = basePath;
                if (*setting.Section)
                {
                    section = section.FindMember(setting.Section);
                    key = MemberPath(key, setting.Section);
                    path = MemberPath(path, setting.Section);
                }
                const bool array = *setting.Selector != 0;
                const size_t count = array ? section.GetArraySize() : 1;
                for (size_t j = 0; j < count; ++j)
                {
                    const auto item = array ? section.GetArrayElement(j) : section;
                    const auto number = item.FindMember(setting.Member);
                    if (!number.IsNumber())
                        continue;
                    auto itemKey = key;
                    C::String label(setting.Label);
                    if (array)
                    {
                        const auto& name = item.FindMember(setting.Selector).AsString();
                        if (name.empty())
                            continue;
                        itemKey += NorvesLib::Debug::TuningGroup::MakeSelector(setting.Selector, name);
                        label += "（" + name + "）";
                    }
                    const float value = float(number.AsNumber());
                    fields.push_back({MemberPath(itemKey, setting.Member),
                                      MemberPath(array ? ElementPath(path, j) : path, setting.Member), label,
                                      setting.Unit, setting.Min, setting.Max, value, value, type == "Lean"});
                }
            }
        }
        return fields;
    }

    void PoseModifierDebugView::RegisterTuning(const C::String& path)
    {
        if (path.empty() || !Engine::GEngine)
            return;
        NorvesLib::Debug::TuningSource source;
        source.Path = path;
        source.MaximumBytes = 1024 * 1024;
        source.Validate = [this](C::Span<const uint8_t> bytes)
        {
            Modifiers candidate;
            P::PoseModifierConfigReport report;
            const C::String json(C::StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            return ParseConfig(json, candidate, report);
        };
        source.Reload = [this]() { return ReloadTuning(); };
        m_Group = Engine::GEngine->GetTuningRegistry().RegisterGroup("pose_modifiers", std::move(source));
        if (!m_Group)
            return;
        m_Group->SetLabel("姿勢の補正");
        m_TuningFields = CollectTuningFields(m_Document.GetRoot());
        for (auto& field : m_TuningFields)
        {
            m_Group->Float(field.Key, &field.Value, field.Min, field.Max, field.Unit, field.Label).Key(field.Key);
        }
        m_Group->SetChangedHandler([this]() { return ApplyTuning(); });
    }

    bool PoseModifierDebugView::ReloadTuning()
    {
        C::VariableArray<uint8_t> bytes;
        if (!Platform::ReadFileBytes(m_Group->GetPath(), bytes).bSuccess || bytes.empty())
            return false;
        const size_t skip = bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
        const C::String json(C::StringView(reinterpret_cast<const char*>(bytes.data() + skip), bytes.size() - skip));
        JsonDocument document;
        if (!JsonDocument::TryParse(json, document))
            return false;
        // 並べ替えには追従する。登録した項目が消えていたら反映前に止める。
        const auto fields = CollectTuningFields(document.GetRoot());
        C::VariableArray<const TuningField*> ordered;
        for (const auto& field : m_TuningFields)
        {
            const auto found = std::find_if(fields.begin(), fields.end(),
                [&](const auto& other) { return other.Key == field.Key; });
            if (found == fields.end())
                return false;
            ordered.push_back(&*found);
        }
        if (!ApplyJson(json, m_bEnabled))
            return false;
        for (size_t i = 0; i < ordered.size(); ++i)
            m_TuningFields[i] = *ordered[i];
        BuildRows();
        return true;
    }

    void PoseModifierDebugView::BalanceLean()
    {
        size_t count = 0, changed = 0;
        double sum = 0, unchangedSum = 0;
        TuningField* moved = nullptr;
        for (auto& field : m_TuningFields)
        {
            if (!field.bLean)
                continue;
            ++count;
            sum += field.Value;
            if (field.Value != field.AppliedValue)
            {
                ++changed;
                moved = &field;
            }
            else
            {
                unchangedSum += field.Value;
            }
        }
        // 既定値は全件が一緒に届く。合計が検証範囲内なら丸め直さない。
        if (!changed || (changed > 1 && std::abs(sum - 1.0) <= 1e-4))
            return;
        if (changed > 1)
            moved = nullptr;
        const double remaining = moved ? 1.0 - moved->Value : 1.0;
        const double others = moved ? unchangedSum : sum;
        const size_t recipients = moved ? count - 1 : count;
        for (auto& field : m_TuningFields)
        {
            if (!field.bLean || &field == moved)
                continue;
            field.Value = float(others > 0 ? remaining * field.Value / others : remaining / recipients);
        }
    }

    bool PoseModifierDebugView::ApplyTuning()
    {
        BalanceLean();
        C::VariableArray<JsonEdit> edits;
        for (const auto& field : m_TuningFields)
        {
            if (field.Value != field.AppliedValue)
                edits.push_back({field.Path, field.Value});
        }
        if (edits.empty())
            return true;

        JsonWriter writer(true);
        CopyJson(writer, m_Document.GetRoot(), nullptr, {}, edits);
        if (!writer.IsComplete())
            m_Report = {P::PoseModifierConfigError::InvalidJson, edits.front().Path};
        const bool applied = writer.IsComplete() && ApplyJson(writer.ToString(), m_bEnabled);
        for (auto& field : m_TuningFields)
        {
            if (applied)
                field.AppliedValue = field.Value;
            else
                field.Value = field.AppliedValue;
        }
        // EditNumber の呼び出し元が行を参照しているので、行は作り直さない。
        if (applied)
        {
            for (auto& row : m_Rows)
            {
                for (auto& field : row.Fields)
                {
                    const auto edit = std::find_if(edits.begin(), edits.end(),
                        [&](const auto& item) { return item.Path == field.Path; });
                    if (edit != edits.end())
                        field.Value = field.AppliedValue = edit->Number;
                }
            }
        }
        return applied;
    }
#endif
    bool PoseModifierDebugView::EditNumber(const C::String& path, double value)
    {
#if NORVES_BUILD_DEVELOPMENT
        const auto field = std::find_if(m_TuningFields.begin(), m_TuningFields.end(),
            [&](const auto& item) { return item.Path == path; });
        if (field != m_TuningFields.end() && field->bLean)
        {
            field->Value = float(value);
            return ApplyTuning();
        }
#endif
        JsonWriter writer(true);
        const JsonEdit edit{path, value};
        CopyJson(writer, m_Document.GetRoot(), nullptr, {}, {&edit, 1});
        if (!writer.IsComplete())
        {
            m_Report = {P::PoseModifierConfigError::InvalidJson, path};
            return false;
        }
        if (!ApplyJson(writer.ToString(), m_bEnabled))
            return false;
#if NORVES_BUILD_DEVELOPMENT
        if (field != m_TuningFields.end())
            field->Value = field->AppliedValue = float(value);
#endif
        return true;
    }
    bool PoseModifierDebugView::EnableConfiguredRow(size_t index)
    {
        const auto config = m_Document.GetRoot().FindMember("modifiers").GetArrayElement(index);
        if (config.FindMember("enabled").AsBool(true))
        {
            return true;
        }
        JsonWriter writer(true);
        const JsonEdit edit{MemberPath(ElementPath("modifiers", index), "enabled"), 1, true};
        CopyJson(writer, m_Document.GetRoot(), nullptr, {}, {&edit, 1});
        return writer.IsComplete() && ApplyJson(writer.ToString(), m_bEnabled);
    }
    void PoseModifierDebugView::UpdateWeight(size_t index)
    {
        auto& row = m_Rows[index];
        if (!row.Parameter.empty())
        {
            if (auto* animator = FindAnimator())
            {
                if (!animator->SetFloat(animator->FindParam(Identity(row.Parameter)), row.bEnabled ? row.Weight : 0))
                {
                    m_Report = {P::PoseModifierConfigError::UnknownParam,
                                MemberPath(ElementPath("modifiers", index), "weight.param")};
                }
            }
        }
        else
        {
            (void)EditNumber(MemberPath(ElementPath("modifiers", index), "weight"), row.bEnabled ? row.Weight : 0);
        }
    }
    void PoseModifierDebugView::OnImGui()
    {
        const bool bVisible = ImGui::Begin("姿勢の後処理");
        if (bVisible && FindAnimator())
        {
            bool bEnabled = m_bEnabled;
            if (ImGui::Checkbox("A: 補正あり / B: 補正なし", &bEnabled))
            {
                if (bEnabled)
                {
                    if (ApplyJson(m_Json, true))
                    {
                        m_bEnabled = true;
                        for (size_t i = 0; i < m_Rows.size(); ++i)
                        {
                            UpdateWeight(i);
                        }
                    }
                }
                else
                {
                    FindAnimator()->ClearModifiers();
                    m_bEnabled = false;
                    RestoreQueries();
                    m_Ground.Probes.clear();
                }
            }
            ImGui::TextUnformatted(m_bEnabled ? "現在: A（補正あり）" : "現在: B（補正なし）");
            // IK の可視化（Debug::VisFlag::IK）。「デバッグ表示」の窓の切り替えと同じ印を読み書きする
            NorvesLib::Debug::VisFlagSet& visFlags = GEngine.GetDebugDraw().GetVisFlags();
            bool bDraw = visFlags.IsEnabled(NorvesLib::Debug::VisFlag::IK);
            if (ImGui::Checkbox("デバッグ描画", &bDraw))
            {
                visFlags.SetEnabled(NorvesLib::Debug::VisFlag::IK, bDraw);
            }
            ImGui::TextUnformatted("地面: 緑=当たり / 赤=外れ・取得不可 / 橙=急斜面");
            ImGui::TextUnformatted("固定点: 水色 / ポールの設定方向・膝: 黄 / 視線: 紫 / ばね先端: 青");
            ImGui::TextUnformatted("ポールは設定方向の参考表示です。実際の解と異なる場合があります。");
            if (ImGui::Button("現在の JSON をコピー"))
            {
                ImGui::SetClipboardText(m_Json.c_str());
            }
            ImGui::TextUnformatted("重みのパラメーター値は実行中の状態です。JSON には設定と結び付けをコピーします。");
            for (size_t i = 0; i < m_Rows.size(); ++i)
            {
                auto& row = m_Rows[i];
                ImGui::PushID(int(i));
                ImGui::Separator();
                const int32_t order = i < m_Modifiers.size() ? m_Modifiers[i]->Order() : row.Order;
                ImGui::Text("%s  順序: %d", row.Type.c_str(), order);
                if (i < m_Modifiers.size())
                {
                    if (const auto* foot = A::FindFootIKModifier(m_Modifiers[i].get());
                        foot && foot->GetSettings().bReapply)
                    {
                        ImGui::Text("解き直し  順序: %d（後段の modifier の後で脚の IK を解き直す）",
                            P::PoseModifierDefaultOrder::FootIKReapply);
                    }
                }
                const bool bPrevious = row.bEnabled;
                bool bChanged = ImGui::Checkbox("有効", &row.bEnabled);
                if (row.bEnabled && !bPrevious && !EnableConfiguredRow(i))
                {
                    row.bEnabled = bPrevious;
                    bChanged = false;
                }
                bChanged = ImGui::SliderFloat("重み", &row.Weight, 0, 1) || bChanged;
                if (bChanged)
                {
                    UpdateWeight(i);
                }
                if (!row.Parameter.empty())
                {
                    ImGui::Text("パラメーター: %s", row.Parameter.c_str());
                }
                if (ImGui::TreeNode("設定の数値"))
                {
                    for (auto& field : row.Fields)
                    {
                        ImGui::DragScalar(field.Path.c_str(), ImGuiDataType_Double, &field.Value, .01f, nullptr, nullptr, "%.6g");
                        if (ImGui::IsItemDeactivatedAfterEdit())
                        {
                            if (EditNumber(field.Path, field.Value))
                            {
                                field.AppliedValue = field.Value;
                            }
                            else
                            {
                                field.Value = field.AppliedValue;
                            }
                        }
                    }
                    ImGui::TreePop();
                }
                if (m_bEnabled && row.bEnabled && i < m_Modifiers.size())
                {
                    if (auto* foot = A::FindFootIKModifier(m_Modifiers[i].get()))
                    {
                        for (size_t leg = 0; leg < foot->GetSettings().Legs.size(); ++leg)
                        {
                            const auto name = foot->GetSettings().Legs[leg].Name.ToString();
                            ImGui::Text("%s: %s / %s", name.c_str(), GroundStatusText(foot->GetLegStatus(leg)),
                                foot->GetLegPlantPhase(leg) == A::EFootPlantPhase::Planted ? "固定中" : "遊脚");
                        }
                    }
                }
                ImGui::PopID();
            }
        }
        else if (bVisible)
        {
            ImGui::TextUnformatted("四足の Animator がありません");
        }
        if (bVisible && m_Report.Error != P::PoseModifierConfigError::None)
        {
            ImGui::Text("適用できません: %s（エラー %u）", ErrorText(m_Report.Error), unsigned(m_Report.Error));
            ImGui::Text("場所: %s", m_Report.Path.empty() ? "ルート" : m_Report.Path.c_str());
            ImGui::TextUnformatted("最後に適用できた設定を保持しています。");
        }
        ImGui::End();
    }
    void PoseModifierDebugView::SubmitDebugDraw()
    {
        auto* animator = FindAnimator();
        auto* entity = animator ? m_World->FindEntityByObjectId(m_EntityId) : nullptr;
        auto* mesh = entity ? entity->GetComponent<Component::SkinnedMeshComponent>() : nullptr;
        auto& draw = GEngine.GetDebugDraw();
        if (draw.IsVisEnabled(NorvesLib::Debug::VisFlag::IK) && mesh && !mesh->IsPendingDestroy())
        {
            const M::Vector4 green(0, 1, 0, 1), red(1, .1f, .1f, 1), orange(1, .5f, 0, 1);
            const M::Vector4 cyan(0, 1, 1, 1), yellow(1, 1, 0, 1), purple(1, 0, 1, 1), blue(.2f, .5f, 1, 1);
            // 他の view の線を残し、この view の追加は最大 8192 頂点に収める。
            const size_t limit = std::min(draw.GetVertexCount() + 8192,
                                          size_t(Rendering::DebugDrawQueue::kMaxDebugLineVertices));
            auto sphere = [&](const M::Vector3& point, const M::Vector4& color)
            {
                if (draw.GetVertexCount() + 144 <= limit)
                {
                    draw.AddSphere(point, .035f, color);
                }
            };
            auto line = [&](const M::Vector3& from, const M::Vector3& to, const M::Vector4& color)
            {
                if (draw.GetVertexCount() + 2 <= limit)
                {
                    draw.AddLine(from, to, color);
                }
            };
            for (const auto& probe : m_Ground.Probes)
            {
                const auto status = probe.Result.Status;
                const auto& color = status == A::EGroundQueryStatus::Hit ? green :
                                    status == A::EGroundQueryStatus::TooSteep ? orange : red;
                line(probe.OriginAbove, probe.OriginAbove - M::Vector3::UnitY * probe.MaxDown, color);
                if (status == A::EGroundQueryStatus::Hit || status == A::EGroundQueryStatus::TooSteep)
                {
                    sphere(probe.Result.Point, color);
                    line(probe.Result.Point, probe.Result.Point + probe.Result.Normal * .2f, color);
                }
            }
            const auto configs = m_Document.GetRoot().FindMember("modifiers");
            const size_t rowCount = std::min(m_Modifiers.size(), m_Rows.size());
            for (size_t i = 0; i < rowCount; ++i)
            {
                if (m_bEnabled && m_Rows[i].bEnabled && m_Rows[i].Weight > 0)
                {
                    if (auto* foot = A::FindFootIKModifier(m_Modifiers[i].get()))
                    {
                        const auto& legs = foot->GetSettings().Legs;
                        for (size_t leg = 0; leg < legs.size(); ++leg)
                        {
                            if (foot->GetLegPlantPhase(leg) == A::EFootPlantPhase::Planted)
                            {
                                sphere(foot->GetLegToeTargetWorld(leg), cyan);
                            }
                            M::Vector3 knee;
                            if (JointPosition(*mesh, legs[leg].Joints[1], knee))
                            {
                                sphere(knee, yellow);
                                auto direction = legs[leg].Pole;
                                if (legs[leg].bAutoPole)
                                {
                                    const auto asset = mesh->GetSkeletalAsset();
                                    const auto skeleton = asset ? asset->GetSkeleton() : nullptr;
                                    const int32_t root = legs[leg].Joints[0];
                                    const int32_t parent = skeleton && root >= 0 &&
                                        size_t(root) < skeleton->GetPoseRuntime().Parents.size() ?
                                        skeleton->GetPoseRuntime().Parents[root] : -1;
                                    M::Transform transform;
                                    if (parent >= 0 && mesh->TryGetJointWorldTransform(uint32_t(parent), transform))
                                    {
                                        direction = transform.TransformDirection(legs[leg].PoleInParent);
                                    }
                                    else if (parent == -1)
                                    {
                                        direction = entity->GetWorldTransform().TransformDirection(legs[leg].PoleInParent);
                                    }
                                }
                                else
                                {
                                    direction = entity->GetWorldTransform().TransformDirection(direction);
                                }
                                if (direction.LengthSquared() > 1e-8f)
                                {
                                    line(knee, knee + direction.Normalized() * .25f, yellow);
                                }
                            }
                        }
                    }
                }
                const auto settings = configs.GetArrayElement(i).FindMember("settings");
                if (m_Rows[i].Type == "Look")
                {
                    M::Vector3 target, head;
                    if (animator->TryResolveLookTarget(target))
                    {
                        sphere(target, purple);
                        if (JointPosition(*mesh, mesh->FindJointIndex(Identity(settings.FindMember("head").AsString())), head))
                        {
                            line(head, target, purple);
                        }
                    }
                }
                if (m_Rows[i].Type == "SpringBone")
                {
                    const auto chains = settings.FindMember("chains");
                    for (size_t chain = 0; chain < chains.GetArraySize(); ++chain)
                    {
                        const auto joints = chains.GetArrayElement(chain).FindMember("joints");
                        M::Vector3 tip;
                        if (joints.GetArraySize() && JointPosition(*mesh,
                            mesh->FindJointIndex(Identity(joints.GetArrayElement(joints.GetArraySize() - 1).AsString())), tip))
                        {
                            sphere(tip, blue);
                        }
                    }
                }
            }
        }
        // 描画しない場合も捨て、次の Tick に古い問い合わせを持ち越さない。
        // DebugDrawQueue は RenderingCoordinator が FramePacket へ移した直後に消す。
        m_Ground.Probes.clear();
    }
} // namespace Game::Debug
#endif

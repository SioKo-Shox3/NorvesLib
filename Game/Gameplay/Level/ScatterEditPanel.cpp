// 画面の命令をモードの更新で実行し、焼き直す前の修正を線で示す。
#include "Gameplay/Level/ScatterEditPanel.h"

#if defined(NORVES_ENABLE_IMGUI) && NORVES_BUILD_DEVELOPMENT

#include "Engine/Engine.h"
#include "Engine/NorvesEngine.h"
#include "Math/MathTypes.h"
#include "Math/Vector4.h"
#include "Rendering/DebugDrawQueue.h"
#include "Rendering/Terrain/TerrainSystem.h"
#include "Scatter/ScatterSystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "imgui.h"

namespace Game::LevelEdit
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    using Core::Scatter::ScatterEditOperation;
    using Core::Scatter::ScatterEditRecord;

    namespace
    {
        const char* OperationLabel(ScatterEditOperation operation)
        {
            switch (operation)
            {
            case ScatterEditOperation::Remove: return "消す";
            case ScatterEditOperation::Modify: return "変える";
            case ScatterEditOperation::Add: return "足す";
            }
            return "不明";
        }

        Math::Vector3 TargetPoint(const ScatterEditRecord& record, const Math::Vector3& origin)
        {
            return record.bHasPosition
                ? Math::Vector3(static_cast<float>(record.PositionX), 0.0f, static_cast<float>(record.PositionZ))
                : origin;
        }
    } // namespace

    ScatterEditPanel::Command& ScatterEditPanel::Enqueue(Action type)
    {
        auto& command = m_Commands.emplace_back();
        command.Type = type;
        return command;
    }

    bool ScatterEditPanel::NeedsGroundPoint() const
    {
        for (const auto& command : m_Commands)
        {
            if (command.Type == Action::Pick || command.Type == Action::Move || command.Type == Action::Add)
            {
                return true;
            }
        }
        return false;
    }

    void ScatterEditPanel::ResetModeState()
    {
        // 前の場面で受けた命令は持ち越さず、開いた記録は保存できるように残す。
        m_Commands.clear();
        m_Names.clear();
        m_bBound = false;
    }

    void ScatterEditPanel::Tick(Engine& engine, const Point* camera, const Point* ground)
    {
        if (m_bExpanded)
        {
            engine.GetScatterSystem().CollectScatterNames(m_Names);
        }
        for (const auto& command : m_Commands)
        {
            Execute(command, engine, ground);
        }
        m_Commands.clear();

        Text status;
        m_bDirty = m_Session.HasUnsavedChanges();
        m_bBound = !m_OpenName.empty() && m_Session.CheckBinding(status);
        if (m_bBound && m_bDrawMarks && camera)
        {
            DrawMarks(engine, *camera);
        }
    }

    void ScatterEditPanel::Execute(const Command& command, Engine& engine, const Point* ground)
    {
        bool bChanged = false;
        switch (command.Type)
        {
        case Action::ChooseScatter:
        {
            m_ChosenName = command.Name;
            const auto path = Core::GEngine.GetRuntimePaths().ResolveAssetPath("Assets/Scatter/" + m_ChosenName + ".edits.json");
            if (path.size() >= sizeof(m_Path))
            {
                m_Path[0] = '\0';
                m_Result = "既定のパスが長すぎます。記録のファイルを入力してください。";
                return;
            }
            std::memcpy(m_Path, path.c_str(), path.size() + 1);
            return;
        }
        case Action::Open:
        case Action::DiscardAndOpen:
        {
            if (m_Session.Bind(engine.GetScatterSystem(), command.Name, command.Path, m_Result,
                               command.Type == Action::DiscardAndOpen))
            {
                m_OpenName = m_Session.GetScatterName();
                m_OpenPath = command.Path;
                const auto species = m_Session.GetSpeciesNames();
                m_Species.assign(species.begin(), species.end());
                m_AddSpecies = 0;
                m_AddName[0] = '\0';
                m_bSelected = false;
                RefreshRows();
            }
            return;
        }
        case Action::Save:
            m_Session.Save(m_Result);
            return;
        case Action::SelectRecord:
            if (m_Session.SelectRecord(command.Index, m_Result))
            {
                RefreshSelection(true);
            }
            return;
        case Action::Pick:
        case Action::Move:
        case Action::Add:
            if (!ground)
            {
                m_Result = "画面の中心の先に地面がありません。";
                return;
            }
            if (command.Type == Action::Pick)
            {
                if (m_Session.SelectInstance(*ground, static_cast<float>(command.Value), m_Result))
                {
                    RefreshSelection(true);
                }
                return;
            }
            if (command.Type == Action::Move)
            {
                bChanged = m_Session.SetPosition(ground->x, ground->z, m_Result);
            }
            else
            {
                bChanged = m_Session.Add(static_cast<uint32_t>(command.Index), command.Name, ground->x, ground->z,
                                         command.Value, command.Scale, m_Result);
            }
            break;
        case Action::Yaw:
            bChanged = m_Session.SetYawDegrees(command.Value, m_Result);
            break;
        case Action::Scale:
            bChanged = m_Session.SetScale(command.Value, m_Result);
            break;
        case Action::Height:
            bChanged = m_Session.SetHeightOffset(command.Value, m_Result);
            break;
        case Action::Remove:
            bChanged = m_Session.Remove(m_Result);
            break;
        case Action::Cancel:
            bChanged = m_Session.CancelEdit(m_Result);
            break;
        }
        if (bChanged)
        {
            RefreshRows();
            RefreshSelection(command.Type == Action::Add || command.Type == Action::Remove || command.Type == Action::Cancel);
        }
    }

    void ScatterEditPanel::RefreshRows()
    {
        // セルの位置は開いたときと編集したときにだけ求める。ID の文字列は表示する行だけで作る。
        m_Rows.clear();
        m_Rows.reserve(m_Session.GetRecordCount());
        for (size_t index = 0; index < m_Session.GetRecordCount(); ++index)
        {
            auto& row = m_Rows.emplace_back();
            row.Record = *m_Session.GetRecord(index);
            row.bMatchesSettings = m_Session.TryGetMarkOrigin(row.Record, row.Origin);
            row.Target = TargetPoint(row.Record, row.Origin);
        }
    }

    void ScatterEditPanel::RefreshSelection(bool bResetInputs)
    {
        Text status;
        m_bSelected = m_Session.GetSelection(m_Selection, status);
        if (!m_bSelected)
        {
            return;
        }
        const auto& record = m_Selection.Record;
        const auto& instance = m_Selection.Instance;
        if (m_Selection.bHasInstance)
        {
            m_SelectedPoint = Point(static_cast<float>(instance.PositionX), 0.0f, static_cast<float>(instance.PositionZ));
        }
        else if (m_Selection.bHasRecord && m_Session.TryGetMarkOrigin(record, m_SelectedPoint))
        {
            m_SelectedPoint = TargetPoint(record, m_SelectedPoint);
        }
        if (bResetInputs)
        {
            m_Yaw = record.bHasYaw ? record.YawDegrees : instance.YawDegrees;
            m_Scale = record.bHasScale ? record.Scale : instance.Scale;
            m_Height = record.bHasHeightOffset ? record.HeightOffsetMeters : 0.0;
        }
    }

    namespace
    {
        using Math::Vector3;
        using Math::Vector4;
        using Core::Rendering::DebugDrawQueue;
        using Core::Rendering::Terrain::TerrainSystem;

        bool OnGround(const TerrainSystem& terrains, Vector3& point)
        {
            if (!std::isfinite(point.x) || !std::isfinite(point.z))
            {
                return false;
            }
            const auto field = terrains.FindTerrain(point.x, point.z);
            if (!field)
            {
                return false;
            }
            point.y = field->SampleHeight(point.x, point.z) + 0.1f;
            return std::isfinite(point.y);
        }

        void DrawCross(DebugDrawQueue& queue, const TerrainSystem& terrains, const Vector3& center,
                       const Vector4& color, bool bDiagonal)
        {
            const Vector3 axis = bDiagonal ? Vector3(0.4f, 0.0f, 0.4f) : Vector3(0.6f, 0.0f, 0.0f);
            for (const auto& offset : {axis, Vector3(-axis.z, 0.0f, axis.x)})
            {
                auto start = center - offset;
                auto end = center + offset;
                if (OnGround(terrains, start) && OnGround(terrains, end))
                {
                    queue.AddLine(start, end, color);
                }
            }
        }

        void DrawSelection(DebugDrawQueue& queue, const TerrainSystem& terrains, const Vector3& center)
        {
            const Vector4 color(1.0f, 0.2f, 1.0f, 1.0f);
            queue.AddLine(center, center + Vector3(0.0f, 3.0f, 0.0f), color);
            constexpr int kSegments = 32;
            Vector3 previous;
            bool bHasPrevious = false;
            for (int index = 0; index <= kSegments; ++index)
            {
                const float angle = Math::Constants::TWO_PI * static_cast<float>(index) / kSegments;
                auto point = center + Vector3(std::cos(angle), 0.0f, std::sin(angle));
                const bool bHasPoint = OnGround(terrains, point);
                if (bHasPrevious && bHasPoint)
                {
                    queue.AddLine(previous, point, color);
                }
                previous = point;
                bHasPrevious = bHasPoint;
            }
        }
    } // namespace

    void ScatterEditPanel::DrawMarks(Engine& engine, const Point& camera) const
    {
        auto& queue = Core::GEngine.GetDebugDraw();
        const auto& terrains = engine.GetTerrainSystem();
        const float rangeSquared = m_Distance * m_Distance;
        const auto visible = [&](Point& point)
        {
            const float dx = point.x - camera.x;
            const float dz = point.z - camera.z;
            return dx * dx + dz * dz <= rangeSquared && OnGround(terrains, point) &&
                   (point - camera).LengthSquared() <= rangeSquared;
        };

        Point selected = m_SelectedPoint;
        if (m_bSelected && m_Selection.bMatchesSettings && visible(selected))
        {
            DrawSelection(queue, terrains, selected);
        }

        // 地形の照会と他の道具と共有する線の数を抑える。選択の印は別に確保する。
        constexpr size_t kMaxMarks = 256;
        size_t drawn = 0;
        for (const auto& row : m_Rows)
        {
            Point target = row.Target;
            if (!row.bMatchesSettings || !visible(target))
            {
                continue;
            }
            switch (row.Record.Operation)
            {
            case ScatterEditOperation::Remove:
                DrawCross(queue, terrains, target, Vector4(1.0f, 0.1f, 0.1f, 1.0f), true);
                break;
            case ScatterEditOperation::Modify:
            {
                const Vector4 yellow(1.0f, 0.9f, 0.1f, 1.0f);
                Point origin = row.Origin;
                if (row.Record.bHasPosition && OnGround(terrains, origin))
                {
                    queue.AddLine(origin, target, yellow);
                }
                DrawCross(queue, terrains, target, yellow, false);
                break;
            }
            case ScatterEditOperation::Add:
                DrawCross(queue, terrains, target, Vector4(0.0f, 1.0f, 0.85f, 1.0f), false);
                break;
            }
            if (++drawn >= kMaxMarks)
            {
                break;
            }
        }
    }

    void ScatterEditPanel::ShowSelection()
    {
        if (!m_bSelected)
        {
            ImGui::TextUnformatted("選択なし");
            return;
        }

        ImGui::TextWrapped("ID  %s", m_Selection.Id.c_str());
        ImGui::Text("種  %s", m_Selection.Species.c_str());
        if (m_Selection.bHasInstance)
        {
            const auto& instance = m_Selection.Instance;
            ImGui::Text("今の位置 [m]  %.2f, %.2f, %.2f", instance.PositionX, instance.PositionY, instance.PositionZ);
            ImGui::Text("今の向き  %.2f 度　大きさ  %.3f", instance.YawDegrees, instance.Scale);
        }

        const auto& record = m_Selection.Record;
        if (m_Selection.bHasRecord)
        {
            ImGui::Text("記録  %s", OperationLabel(record.Operation));
            if (record.bHasPosition)
            {
                ImGui::Text("位置 X, Z [m]  %.2f, %.2f", record.PositionX, record.PositionZ);
            }
            if (record.bHasYaw)
            {
                ImGui::Text("向き  %.2f 度", record.YawDegrees);
            }
            if (record.bHasScale)
            {
                ImGui::Text("大きさ  %.3f", record.Scale);
            }
            if (record.bHasHeightOffset)
            {
                ImGui::Text("地面からの高さの差  %.3f m", record.HeightOffsetMeters);
            }
        }
        else
        {
            ImGui::TextUnformatted("記録なし");
        }
        if (!m_Selection.bMatchesSettings)
        {
            ImGui::TextWrapped("対象なし。今の設定と合わないため、取り消しだけできます。");
        }

        ImGui::BeginDisabled(!m_Selection.bMatchesSettings);
        if (ImGui::Button("画面の中心へ動かす"))
        {
            Enqueue(Action::Move);
        }
        ImGui::InputDouble("向き [度]", &m_Yaw);
        if (ImGui::Button("向きを記録する"))
        {
            Enqueue(Action::Yaw).Value = m_Yaw;
        }
        ImGui::InputDouble("大きさ", &m_Scale);
        if (ImGui::Button("大きさを記録する"))
        {
            Enqueue(Action::Scale).Value = m_Scale;
        }
        ImGui::InputDouble("地面からの高さの差 [m]", &m_Height);
        if (ImGui::Button("高さの差を記録する"))
        {
            Enqueue(Action::Height).Value = m_Height;
        }
        if (ImGui::Button("消す"))
        {
            Enqueue(Action::Remove);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!m_Selection.bHasRecord);
        if (ImGui::Button("修正を取り消す"))
        {
            Enqueue(Action::Cancel);
        }
        ImGui::EndDisabled();
    }

    void ScatterEditPanel::ShowRecords()
    {
        ImGui::TextUnformatted("記録の一覧");
        if (ImGui::BeginChild("Records", ImVec2(0.0f, ImGui::GetTextLineHeightWithSpacing() * 7.0f),
                              ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
        {
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(m_Rows.size()));
            while (clipper.Step())
            {
                for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index)
                {
                    const auto& row = m_Rows[index];
                    Text label = row.bMatchesSettings ? "" : "対象なし　";
                    label += OperationLabel(row.Record.Operation);
                    label += "　";
                    label += Core::Scatter::FormatScatterEditId(row.Record);
                    const bool bSelected = m_bSelected && m_Selection.bHasRecord &&
                        Core::Scatter::CompareScatterEditId(m_Selection.Record, row.Record) == 0;
                    ImGui::PushID(index);
                    if (ImGui::Selectable(label.c_str(), bSelected))
                    {
                        Enqueue(Action::SelectRecord).Index = index;
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
    }

    void ScatterEditPanel::OnImGui()
    {
        m_bExpanded = ImGui::CollapsingHeader("散布の個体の修正");
        if (!m_bExpanded)
        {
            return;
        }
        ImGui::PushID("ScatterEdits");
        if (ImGui::BeginCombo("散布", m_ChosenName.empty() ? "選んでください" : m_ChosenName.c_str()))
        {
            for (const auto& name : m_Names)
            {
                if (ImGui::Selectable(name.c_str(), name == m_ChosenName))
                {
                    Enqueue(Action::ChooseScatter).Name = name;
                }
            }
            ImGui::EndCombo();
        }
        if (m_Names.empty())
        {
            ImGui::TextUnformatted("名前の付いた散布がありません。");
        }
        ImGui::InputText("記録のファイル", m_Path, sizeof(m_Path));
        ImGui::TextWrapped("記録のファイルは散布のスペックと同じフォルダに置いてください。");
        ImGui::BeginDisabled(m_ChosenName.empty() || !m_Path[0]);
        const bool bOpen = ImGui::Button("記録を開く");
        const bool bDiscard = m_bDirty && ImGui::Button("未保存の変更を捨てて開く");
        if (bOpen || bDiscard)
        {
            auto& command = Enqueue(bDiscard ? Action::DiscardAndOpen : Action::Open);
            command.Name = m_ChosenName;
            command.Path = m_Path;
        }
        ImGui::EndDisabled();

        if (!m_OpenName.empty())
        {
            ImGui::Separator();
            ImGui::Text("編集中の散布  %s", m_OpenName.c_str());
            ImGui::TextWrapped("保存先  %s", m_OpenPath.c_str());
            if (!m_bBound)
            {
                ImGui::TextWrapped("散布が外れたか、データが替わりました。保存してから記録を開き直してください。");
            }

            ImGui::BeginDisabled(!m_bBound);
            ImGui::Checkbox("修正の印を描く", &m_bDrawMarks);
            ImGui::SliderFloat("表示する距離 [m]", &m_Distance, 1.0f, 2000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SliderFloat("探す半径 [m]", &m_Radius, 0.5f, 32.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::TextWrapped("画面中央の地面の点を中心に、高さの差も含めて球の中を探します。その中で水平距離が最も短い個体を選びます。");
            if (ImGui::Button("画面の中心の個体を選ぶ"))
            {
                Enqueue(Action::Pick).Value = m_Radius;
            }
            ShowSelection();

            ImGui::Separator();
            ImGui::PushID("Add");
            ImGui::TextUnformatted("足す");
            ImGui::BeginDisabled(m_Species.empty());
            if (ImGui::BeginCombo("種", m_Species.empty() ? "種なし" : m_Species[m_AddSpecies].c_str()))
            {
                for (uint32_t index = 0; index < m_Species.size(); ++index)
                {
                    if (ImGui::Selectable(m_Species[index].c_str(), index == m_AddSpecies))
                    {
                        m_AddSpecies = index;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::InputText("名前（空なら自動）", m_AddName, sizeof(m_AddName));
            ImGui::InputDouble("向き [度]", &m_AddYaw);
            ImGui::InputDouble("大きさ", &m_AddScale);
            if (ImGui::Button("画面の中心に足す"))
            {
                auto& command = Enqueue(Action::Add);
                command.Index = m_AddSpecies;
                command.Name = m_AddName;
                command.Value = m_AddYaw;
                command.Scale = m_AddScale;
            }
            ImGui::EndDisabled();
            ImGui::PopID();
            ShowRecords();
            ImGui::EndDisabled();

            if (ImGui::Button("保存"))
            {
                Enqueue(Action::Save);
            }
            ImGui::SameLine();
            ImGui::Text("記録 %zu 件　未保存の変更%s", m_Rows.size(), m_bDirty ? "あり" : "なし");
            ImGui::TextUnformatted("焼き直すと画面に反映されます");
        }
        if (!m_Result.empty())
        {
            ImGui::TextWrapped("%s", m_Result.c_str());
        }
        ImGui::PopID();
    }
} // namespace Game::LevelEdit

#endif // NORVES_ENABLE_IMGUI && NORVES_BUILD_DEVELOPMENT

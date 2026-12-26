// 選んだキーとアニメのクリップを編集し、イベントと診断を一覧で描く。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorInspectorPanel.h"
#include "Cutscene/CutsceneEditorState.h"
#include "Math/QuaternionUtils.h"
#include <algorithm>
#include <cstdio>
#include "imgui.h"

namespace Game::Cutscene
{
    using namespace NorvesLib::Modules::Cinematic;
    namespace Math = NorvesLib::Math;

    namespace
    {
        constexpr float RadiansPerDegree = Math::Constants::PI / 180.0f;

        const char* ChannelName(TimelineChannelId channel)
        {
            switch (channel)
            {
            case TimelineChannelId::CameraPosition: return "カメラの位置";
            case TimelineChannelId::CameraRotation: return "カメラの回転";
            case TimelineChannelId::CameraFocalLengthMm: return "焦点距離 (mm)";
            case TimelineChannelId::CameraAperture: return "絞り";
            case TimelineChannelId::CameraExposureEV100: return "露出 (EV100)";
            case TimelineChannelId::CameraFocusDistance: return "ピントの距離 (m)";
            case TimelineChannelId::CameraLetterbox: return "レターボックス";
            case TimelineChannelId::CameraFade: return "フェード";
            case TimelineChannelId::TransformPosition: return "位置";
            case TimelineChannelId::TransformRotation: return "回転";
            case TimelineChannelId::VisibilityKeys: return "表示";
            case TimelineChannelId::EnvSunAltitudeDegrees: return "太陽の高度 (度)";
            case TimelineChannelId::EnvSunAzimuthDegrees: return "太陽の方位角 (度)";
            case TimelineChannelId::EnvFog: return "霧の濃さ";
            case TimelineChannelId::EnvTimeOfDayHours: return "時刻 (時)";
            case TimelineChannelId::EnvRainIntensity: return "雨量";
            case TimelineChannelId::EnvCloudCover: return "雲量";
            case TimelineChannelId::PostExposureCompensation: return "露出補正";
            }
            return "";
        }

        void DrawTime(const char* label, TimelineTick tick, TimelineTick step)
        {
            ImGui::TextWrapped("%s %lld フレーム (%.6f 秒)", label, tick / step, TimelineTicksToSeconds(tick));
        }

        bool IsTrackLocked(const CutsceneEditorState& state, int32_t trackIndex)
        {
            return trackIndex >= 0 && static_cast<size_t>(trackIndex) < state.TrackFlags.size() &&
                   state.TrackFlags[trackIndex].bLocked;
        }

        void DrawInterpolation(TimelineEditModel& model, const TimelineKeyInfo& first, bool bLocked)
        {
            constexpr const char* Interps[] = {"段", "直線", "ベジェ曲線", "キャットマル-ロム曲線", "イージング"};
            constexpr const char* Eases[] = {
                "直線", "2次の加速", "2次の減速", "2次の加速と減速",
                "3次の加速", "3次の減速", "3次の加速と減速",
                "正弦波の加速", "正弦波の減速", "正弦波の加速と減速", "なめらかな段差"
            };
            const auto& selection = model.GetSelection();
            int interp = static_cast<int>(first.Interp);
            int ease = static_cast<int>(first.Ease);
            // 異なる設定を含むときは先頭の設定を選択済みにせず、同じ種類にもそろえられるようにする。
            for (size_t i = 1; i < selection.size(); ++i)
            {
                TimelineKeyInfo other;
                if (model.TryGetKeyInfo(selection[i], other))
                {
                    if (other.Interp != first.Interp)
                    {
                        interp = -1;
                    }
                    if (other.Ease != first.Ease)
                    {
                        ease = -1;
                    }
                }
            }
            if (ImGui::Combo(interp < 0 ? "補間(混在)###interp" : "補間###interp", &interp, Interps, IM_ARRAYSIZE(Interps)) &&
                !bLocked)
            {
                model.SetInterp(static_cast<TimelineInterp>(interp), first.Ease);
            }
            if (selection.size() > 1 || first.Interp == TimelineInterp::Ease)
            {
                const char* label = ease < 0 ? "イージング(混在)###ease" : "イージング###ease";
                ImGui::SetNextItemWidth(-ImGui::CalcTextSize(label, nullptr, true).x - ImGui::GetStyle().ItemInnerSpacing.x);
                if (ImGui::Combo(label, &ease, Eases, IM_ARRAYSIZE(Eases)) && !bLocked)
                {
                    model.SetInterp(TimelineInterp::Ease, static_cast<TimelineEase>(ease));
                }
            }
        }

        void MarkActiveEdit(CutsceneEditorState& state)
        {
            if (ImGui::IsItemActive())
            {
                state.bEditInProgress = true;
            }
        }

        bool DrawValue(CutsceneEditorState& state, TimelineKeyValue& value, float values[3], bool& bChecked)
        {
            switch (value.Type)
            {
            case TimelineKeyValueType::Float:
                ImGui::DragFloat("値##scalar", values, 0.01f);
                break;
            case TimelineKeyValueType::Vector3:
                ImGui::DragFloat3("位置##position", values, 0.01f);
                break;
            case TimelineKeyValueType::Quaternion:
                ImGui::DragFloat3("回転(度)##rotation", values, 0.1f);
                break;
            case TimelineKeyValueType::Bool:
                ImGui::Checkbox("表示する##visible", &bChecked);
                break;
            }
            MarkActiveEdit(state);
            if (!ImGui::IsItemDeactivatedAfterEdit())
            {
                return false;
            }
            switch (value.Type)
            {
            case TimelineKeyValueType::Float:
                value.Float = values[0];
                break;
            case TimelineKeyValueType::Vector3:
                value.Vector = {values[0], values[1], values[2]};
                break;
            case TimelineKeyValueType::Quaternion:
                value.Rotation = Math::QuaternionUtils::FromEulerAngles(
                    Math::Vector3(values[0], values[1], values[2]) * RadiansPerDegree);
                break;
            case TimelineKeyValueType::Bool:
                value.bBool = bChecked;
                break;
            }
            return true;
        }

        bool DrawHandle(CutsceneEditorState& state, const char* label, float handle[2])
        {
            ImGui::DragFloat2(label, handle, 0.005f);
            MarkActiveEdit(state);
            handle[0] = std::clamp(handle[0], 0.0f, 1.0f);
            return ImGui::IsItemDeactivatedAfterEdit();
        }

        void DrawClipTime(const TimelineAnimationClip& clip, TimelineTick step)
        {
            ImGui::TextWrapped("%s", clip.Clip.c_str());
            DrawTime("開始", clip.Start, step);
            DrawTime("終端", clip.End, step);
            const TimelineTick length = clip.End - clip.Start;
            ImGui::TextWrapped("配置の長さ %.6f 秒 (%.3f フレーム)", TimelineTicksToSeconds(length),
                               static_cast<double>(length) / static_cast<double>(step));
            if (clip.ClipEndSeconds == 0.0f)
            {
                ImGui::TextUnformatted("元の範囲 (終端なし)");
            }
            else if (clip.Rate > 0.0f)
            {
                const double seconds = (static_cast<double>(clip.ClipEndSeconds) - clip.ClipStartSeconds) / clip.Rate;
                ImGui::TextWrapped("元の範囲の再生時間 %.6f 秒", seconds);
            }
        }

        constexpr ImGuiTableFlags ListFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                             ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;

        void DrawEvents(CutsceneEditorState& state, const Container::VariableArray<TimelineEventRef>& events)
        {
            if (!ImGui::BeginTable("##events", 4, ListFlags))
            {
                return;
            }
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("フレーム", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 7);
            ImGui::TableSetupColumn("秒", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 8);
            ImGui::TableSetupColumn("トラック");
            ImGui::TableSetupColumn("名前");
            ImGui::TableHeadersRow();

            const auto& tracks = state.Model.GetTimeline().Tracks;
            const TimelineTick step = state.Model.GetTicksPerFrame();
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(events.size()));
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const auto& row = events[i];
                    const auto& track = tracks[row.TrackIndex];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::PushID(i);
                    char frame[48];
                    std::snprintf(frame, sizeof(frame), "%lld###frame", row.Tick / step);
                    if (ImGui::Selectable(frame, state.Playhead == row.Tick, ImGuiSelectableFlags_SpanAllColumns))
                    {
                        state.Playhead = row.Tick;
                        state.bPlaying = false;
                    }
                    ImGui::PopID();
                    ImGui::TableNextColumn();
                    ImGui::Text("%.6f", TimelineTicksToSeconds(row.Tick));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(track.Name.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(track.Event.Events[row.ItemIndex].Name.c_str());
                }
            }
            ImGui::EndTable();
        }

        void DrawDiagnosticRows(const TimelineDiagnostics& diagnostics)
        {
            for (const auto& entry : diagnostics.Entries)
            {
                const bool bError = entry.Severity == TimelineDiagnosticSeverity::Error;
                if (bError)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(bError ? "エラー" : "警告");
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", entry.Path.c_str());
                ImGui::TableNextColumn();
                ImGui::TextWrapped("%s", entry.Message.c_str());
                if (bError)
                {
                    ImGui::PopStyleColor();
                }
            }
        }
    } // namespace

    void CutsceneEditorInspectorPanel::DrawKeys(CutsceneEditorState& state)
    {
        auto& model = state.Model;
        const auto& selection = model.GetSelection();
        TimelineKeyInfo info;
        if (selection.empty() || !model.TryGetKeyInfo(selection.front(), info))
        {
            m_Key = {};
            ImGui::TextWrapped("キーを選ぶと、ここで値を編集できます");
            return;
        }
        const bool bLocked = std::any_of(selection.begin(), selection.end(), [&state](const TimelineKeyRef& key)
        {
            return IsTrackLocked(state, key.Channel.TrackIndex);
        });
        if (bLocked)
        {
            ImGui::TextDisabled("ロック中のトラックのキーは編集できません");
        }
        if (selection.size() > 1)
        {
            m_Key = {};
            ImGui::Text("選択中のキー %zu 件", selection.size());
            ImGui::BeginDisabled(bLocked);
            DrawInterpolation(model, info, bLocked);
            if (ImGui::Button("削除##deleteKeys") && !bLocked)
            {
                model.DeleteKeys();
            }
            ImGui::EndDisabled();
            return;
        }

        const TimelineKeyRef key = selection.front();
        if (bLocked || key != m_Key)
        {
            m_Key = key;
            const auto& value = info.Value;
            const auto vector = value.Type == TimelineKeyValueType::Quaternion
                ? Math::QuaternionUtils::ToEulerAngles(value.Rotation) / RadiansPerDegree : value.Vector;
            m_Value[0] = value.Type == TimelineKeyValueType::Float ? value.Float : vector.x;
            m_Value[1] = vector.y;
            m_Value[2] = vector.z;
            m_bBool = value.bBool;
            m_TangentIn[0] = info.TangentIn.X;
            m_TangentIn[1] = info.TangentIn.Y;
            m_TangentOut[0] = info.TangentOut.X;
            m_TangentOut[1] = info.TangentOut.Y;

            // 選んだキーに入る区間の補間は、同じチャンネルの直前のキーが決める。
            model.CollectKeyTicks(key.Channel, m_KeyTicks);
            const auto current = std::lower_bound(m_KeyTicks.begin(), m_KeyTicks.end(), key.Tick);
            TimelineKeyInfo prevInfo;
            m_bPrevBezier = current != m_KeyTicks.begin() && current != m_KeyTicks.end() && *current == key.Tick &&
                            model.TryGetKeyInfo({key.Channel, *(current - 1)}, prevInfo) &&
                            prevInfo.Interp == TimelineInterp::Bezier;
        }

        // 数値の直接入力中に選択が変わっても、入力欄の内容を別のキーに引き継がない。
        char keyId[80];
        std::snprintf(keyId, sizeof(keyId), "%d/%d/%d/%lld", key.Channel.TrackIndex, key.Channel.ShotIndex,
                      static_cast<int>(key.Channel.Channel), key.Tick);
        ImGui::PushID(keyId);
        DrawTime(ChannelName(key.Channel.Channel), key.Tick, model.GetTicksPerFrame());
        ImGui::BeginDisabled(bLocked);
        if (DrawValue(state, info.Value, m_Value, m_bBool) && !bLocked)
        {
            model.SetValue(key, info.Value);
            m_Key = {};
        }
        DrawInterpolation(model, info, bLocked);
        const bool bShowOut = info.Interp == TimelineInterp::Bezier;
        if (m_bPrevBezier || bShowOut)
        {
            ImGui::TextUnformatted("ハンドル (時間の割合, 値の割合)");
            const bool bIn = m_bPrevBezier && DrawHandle(state, "入り##in", m_TangentIn);
            const bool bOut = bShowOut && DrawHandle(state, "出##out", m_TangentOut);
            if ((bIn || bOut) && !bLocked)
            {
                model.SetBezierHandles(key, {m_TangentIn[0], m_TangentIn[1]}, {m_TangentOut[0], m_TangentOut[1]});
                m_Key = {};
            }
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void CutsceneEditorInspectorPanel::DrawClips(CutsceneEditorState& state)
    {
        auto& model = state.Model;
        const int32_t trackIndex = state.SelectedTrack;
        const auto& timeline = model.GetTimeline();
        if (trackIndex < 0 || static_cast<size_t>(trackIndex) >= timeline.Tracks.size() ||
            timeline.Tracks[trackIndex].Kind != TimelineTrackKind::Animation)
        {
            m_ClipTrack = -1;
            return;
        }
        const bool bLocked = IsTrackLocked(state, trackIndex);
        const auto& clips = timeline.Tracks[trackIndex].Animation.Clips;
        if (bLocked || m_ClipTrack != trackIndex || m_ClipRanges.size() != clips.size())
        {
            m_ClipTrack = trackIndex;
            m_ClipRanges.clear();
            for (const auto& clip : clips)
            {
                m_ClipRanges.push_back({clip.ClipStartSeconds, clip.ClipEndSeconds, clip.Rate});
            }
        }

        ImGui::SeparatorText("アニメのクリップ");
        if (bLocked)
        {
            ImGui::TextDisabled("ロック中のトラックのクリップは編集できません");
        }
        ImGui::PushID(trackIndex);
        int32_t edited = -1;
        for (size_t i = 0; i < clips.size(); ++i)
        {
            if (i != 0)
            {
                ImGui::Separator();
            }
            ImGui::PushID(static_cast<int>(i));
            DrawClipTime(clips[i], model.GetTicksPerFrame());
            auto& range = m_ClipRanges[i];
            ImGui::BeginDisabled(bLocked);
            ImGui::DragFloat("開始(秒)##clipStart", &range.Start, 0.01f);
            MarkActiveEdit(state);
            const bool bStart = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DragFloat("終端(秒)##clipEnd", &range.End, 0.01f);
            MarkActiveEdit(state);
            const bool bEnd = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::DragFloat("再生速度##rate", &range.Rate, 0.01f);
            MarkActiveEdit(state);
            if (ImGui::IsItemDeactivatedAfterEdit() || bStart || bEnd)
            {
                edited = static_cast<int32_t>(i);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::PopID();

        // 確定すると文書が入れ替わるので、一覧を描き終えてから反映する。
        if (edited >= 0 && !bLocked)
        {
            auto& range = m_ClipRanges[edited];
            if (!model.SetClipRange(trackIndex, edited, range.Start, range.End, range.Rate))
            {
                const auto& clip = clips[edited];
                range = {clip.ClipStartSeconds, clip.ClipEndSeconds, clip.Rate};
            }
        }
    }

    void CutsceneEditorInspectorPanel::Draw(CutsceneEditorState& state)
    {
        if (!state.bDocumentLoaded)
        {
            return;
        }
        if (m_EditRevision != state.Model.GetRevision())
        {
            m_EditRevision = state.Model.GetRevision();
            m_Key = {};
            m_ClipTrack = -1;
        }
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.58f);
        DrawKeys(state);
        DrawClips(state);
        ImGui::PopItemWidth();
    }

    void CutsceneEditorInspectorPanel::DrawLists(CutsceneEditorState& state)
    {
        if (!ImGui::BeginTabBar("##cutsceneLists"))
        {
            return;
        }
        char label[128];
        if (state.bDocumentLoaded)
        {
            if (m_EventRevision != state.Model.GetRevision())
            {
                // 収集範囲は終端を含まないため、文書で許す最大時刻の次まで取る。
                TimelineEvaluator::CollectEvents(state.Model.GetTimeline(), -TimelineMaxAbsTick, TimelineMaxAbsTick + 1, m_Events);
                m_Events.erase(std::remove_if(m_Events.begin(), m_Events.end(), [](const TimelineEventRef& row)
                {
                    return row.Kind != TimelineTrackKind::Event;
                }), m_Events.end());
                m_EventRevision = state.Model.GetRevision();
            }
            std::snprintf(label, sizeof(label), "イベント (%zu)###eventTab", m_Events.size());
            if (ImGui::BeginTabItem(label))
            {
                DrawEvents(state, m_Events);
                ImGui::EndTabItem();
            }
        }

        const auto& load = state.LoadDiagnostics;
        const auto& lint = state.LintDiagnostics;
        std::snprintf(label, sizeof(label), "診断 (エラー %zu・警告 %zu)###diagnosticTab",
                      load.CountErrors() + lint.CountErrors(), load.CountWarnings() + lint.CountWarnings());
        if (ImGui::BeginTabItem(label))
        {
            if (ImGui::BeginTable("##diagnostics", 3, ListFlags))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("種類", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5);
                ImGui::TableSetupColumn("パス", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("内容", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                ImGui::TableHeadersRow();
                DrawDiagnosticRows(load);
                DrawDiagnosticRows(lint);
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
} // namespace Game::Cutscene

#endif

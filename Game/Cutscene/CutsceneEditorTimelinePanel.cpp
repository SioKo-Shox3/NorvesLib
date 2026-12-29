// トラックの木とレーンを同じ行に描き、時間軸の表示と再生位置を操作する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorTimelinePanel.h"
#include "Cutscene/CutsceneEditorImGuiInput.h"
#include "Cutscene/CutsceneEditorState.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "imgui.h"
#include "imgui_internal.h"

namespace Game::Cutscene
{
    namespace
    {
        using namespace NorvesLib::Modules::Cinematic;

        const char* TrackLabel(TimelineTrackKind kind)
        {
            switch (kind)
            {
            case TimelineTrackKind::Camera: return "カメラ";
            case TimelineTrackKind::Transform: return "移動";
            case TimelineTrackKind::Visibility: return "表示";
            case TimelineTrackKind::Animation: return "アニメ";
            case TimelineTrackKind::Env: return "環境";
            case TimelineTrackKind::Post: return "ポスト";
            case TimelineTrackKind::Audio: return "音";
            case TimelineTrackKind::Subtitle: return "字幕";
            case TimelineTrackKind::Event: return "イベント";
            case TimelineTrackKind::Control: return "制御";
            case TimelineTrackKind::Lifecycle: return "出入り";
            case TimelineTrackKind::VideoClip: return "動画";
            }
            return "";
        }

        struct ChannelLabel
        {
            TimelineChannelId Id;
            const char* Label;
        };

        constexpr ChannelLabel Channels[] = {
            {TimelineChannelId::CameraPosition, "位置"},
            {TimelineChannelId::CameraRotation, "回転"},
            {TimelineChannelId::CameraFocalLengthMm, "焦点距離"},
            {TimelineChannelId::CameraAperture, "絞り"},
            {TimelineChannelId::CameraExposureEV100, "露出"},
            {TimelineChannelId::CameraFocusDistance, "ピント"},
            {TimelineChannelId::CameraLetterbox, "レターボックス"},
            {TimelineChannelId::CameraFade, "フェード"},
            {TimelineChannelId::TransformPosition, "位置"},
            {TimelineChannelId::TransformRotation, "回転"},
            {TimelineChannelId::VisibilityKeys, "表示"},
            {TimelineChannelId::EnvSunAltitudeDegrees, "太陽の高度"},
            {TimelineChannelId::EnvSunAzimuthDegrees, "太陽の方位"},
            {TimelineChannelId::EnvFog, "霧"},
            {TimelineChannelId::EnvTimeOfDayHours, "時刻"},
            {TimelineChannelId::EnvRainIntensity, "雨量"},
            {TimelineChannelId::EnvCloudCover, "雲量"},
            {TimelineChannelId::PostExposureCompensation, "露出補正"},
        };

        bool TrackCheckbox(const char* id, const char* label, bool& value)
        {
            const bool bChanged = ImGui::Checkbox(id, &value);
            ImGui::SetItemTooltip("%s", label);
            return bChanged;
        }

        constexpr ImGuiTreeNodeFlags NodeFlags = ImGuiTreeNodeFlags_NoTreePushOnOpen |
            ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;

        void DeselectLockedKeys(CutsceneEditorState& state)
        {
            const auto& selection = state.Model.GetSelection();
            // 選択を外すたびに後続の添字が詰まるので、末尾から調べる。
            for (size_t i = selection.size(); i > 0; --i)
            {
                const auto key = selection[i - 1];
                if (state.TrackFlags[key.Channel.TrackIndex].bLocked)
                {
                    state.Model.DeselectKey(key);
                }
            }
        }

        bool DrawTrack(CutsceneEditorState& state, int32_t index, const char* label, bool bHasChildren)
        {
            ImGui::PushID(index);
            ImGuiTreeNodeFlags options = NodeFlags | ImGuiTreeNodeFlags_OpenOnArrow;
            if (!bHasChildren)
            {
                options |= ImGuiTreeNodeFlags_Leaf;
            }
            if (state.SelectedTrack == index)
            {
                options |= ImGuiTreeNodeFlags_Selected;
            }
            // 長い名前の描画とクリックの範囲を、右端のチェックの手前で切る。
            constexpr float gap = 3.0f;
            const float height = ImGui::GetFrameHeight();
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const float controls = std::max(ImGui::GetTreeNodeToLabelSpacing(),
                ImGui::GetContentRegionAvail().x - 3.0f * height - 2.0f * gap);
            const auto& name = state.Model.GetTimeline().Tracks[index].Name;
            ImGui::PushClipRect(pos, {pos.x + controls - gap, pos.y + height}, true);
            const bool bOpen = ImGui::TreeNodeEx("##track", options, "%s  %s", label, name.c_str());
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
            {
                state.SelectedTrack = index;
            }
            ImGui::SetItemTooltip("%s  %s", label, name.c_str());
            ImGui::PopClipRect();

            auto& flags = state.TrackFlags[index];
            ImGui::SameLine(controls);
            if (TrackCheckbox("##enabled", "有効", flags.bEnabled))
            {
                ++state.TrackFlagsSerial;
            }
            ImGui::SameLine(0.0f, gap);
            if (TrackCheckbox("##locked", "ロック", flags.bLocked) && flags.bLocked)
            {
                DeselectLockedKeys(state);
            }
            ImGui::SameLine(0.0f, gap);
            if (TrackCheckbox("##solo", "ソロ", flags.bSolo))
            {
                ++state.TrackFlagsSerial;
            }
            ImGui::PopID();
            return bOpen;
        }

        // 目盛りは 1、2、5 の倍数から、ラベルが重ならない最小の間隔を選ぶ。
        TimelineTick RulerStep(float unitWidth, float labelWidth)
        {
            TimelineTick step = 1;
            while (static_cast<double>(step) * unitWidth * 5 < labelWidth)
            {
                step *= 10;
            }
            if (static_cast<double>(step) * unitWidth >= labelWidth)
            {
                return step;
            }
            return step * (static_cast<double>(step) * unitWidth * 2 >= labelWidth ? 2 : 5);
        }
    } // namespace

    void CutsceneEditorTimelinePanel::BuildRows(const TimelineEditModel& model)
    {
        m_Rows.clear();
        const auto& tracks = model.GetTimeline().Tracks;
        for (size_t i = 0; i < tracks.size(); ++i)
        {
            const auto& track = tracks[i];
            const auto index = static_cast<int32_t>(i);
            m_Rows.push_back({RowKind::Track, {index, -1}, TrackLabel(track.Kind)});
            const auto addChannels = [&](int32_t shot)
            {
                for (const auto& channel : Channels)
                {
                    const TimelineChannelRef ref{index, shot, channel.Id};
                    if (GetTimelineChannelTrackKind(channel.Id) == track.Kind && model.HasChannel(ref))
                    {
                        m_Rows.push_back({RowKind::Channel, ref, channel.Label});
                    }
                }
            };
            if (track.Kind == TimelineTrackKind::Camera)
            {
                for (size_t j = 0; j < track.Camera.Shots.size(); ++j)
                {
                    const auto shot = static_cast<int32_t>(j);
                    m_Rows.push_back({RowKind::Shot, {index, shot}, "ショット"});
                    addChannels(shot);
                }
            }
            else
            {
                addChannels(-1);
            }
        }
    }

    float CutsceneEditorTimelinePanel::TickToX(TimelineTick tick, float left) const
    {
        return left + static_cast<float>(TimelineTicksToSeconds(tick - m_ViewStartTick) * m_PixelsPerSecond);
    }

    CutsceneEditorTimelinePanel::TimelineTick CutsceneEditorTimelinePanel::XToTick(float x, float left) const
    {
        return m_ViewStartTick + TimelineSecondsToTicks(static_cast<double>(x - left) / m_PixelsPerSecond);
    }

    void CutsceneEditorTimelinePanel::DrawTimeLines(const CutsceneEditorState& state, const LaneRect& rect) const
    {
        const auto line = [&](TimelineTick tick, ImU32 color, float width)
        {
            const float x = TickToX(tick, rect.Left);
            if (x >= rect.Left && x <= rect.Right)
            {
                ImGui::GetWindowDrawList()->AddLine({x, rect.Top}, {x, rect.Bottom}, color, width);
            }
        };
        line(state.Model.GetTimeline().Duration, IM_COL32(215, 220, 232, 175), 1.0f);
        line(state.Playhead, IM_COL32(255, 92, 74, 255), 2.0f);
    }

    void CutsceneEditorTimelinePanel::DrawRuler(CutsceneEditorState& state, const LaneRect& rect)
    {
        const auto& io = ImGui::GetIO();
        const bool bOverLane = ImGui::TableGetHoveredColumn() == 1 && ImGui::IsWindowHovered();
        if (bOverLane && IsCutsceneEditorCtrlDown())
        {
            // 次のフレームで表が縦にスクロールしないよう、ホイールを回していない間も毎フレーム所有権を取る。
            ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetID("##timelineZoomWheel"));
            if (io.MouseWheel != 0.0f)
            {
                const TimelineTick anchor = XToTick(io.MousePos.x, rect.Left);
                m_PixelsPerSecond = std::clamp(m_PixelsPerSecond * std::pow(1.2f, io.MouseWheel), 10.0f, 4000.0f);
                m_ViewStartTick += anchor - XToTick(io.MousePos.x, rect.Left);
            }
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
        {
            m_bPanning = bOverLane;
        }
        m_bPanning = m_bPanning && ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        if (m_bPanning && !ImGui::IsMouseClicked(ImGuiMouseButton_Middle) && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
        {
            m_ViewStartTick -= TimelineSecondsToTicks(static_cast<double>(io.MouseDelta.x) / m_PixelsPerSecond);
        }
        m_ViewStartTick = std::clamp<TimelineTick>(m_ViewStartTick, 0, TimelineMaxAbsTick);

        ImGui::InvisibleButton("##ruler", {rect.Right - rect.Left, rect.Bottom - rect.Top});
        m_bScrubbing = ImGui::IsItemActive();
        const TimelineTick duration = std::max<TimelineTick>(0, state.Model.GetTimeline().Duration);
        if (m_bScrubbing)
        {
            TimelineTick tick = XToTick(io.MousePos.x, rect.Left);
            if (state.Model.GetSettings().bSnapToFrame)
            {
                tick = state.Model.SnapTick(tick);
            }
            state.Playhead = std::clamp<TimelineTick>(tick, 0, duration);
            state.bPlaying = false;
        }

        auto* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect({rect.Left, rect.Top}, {rect.Right, rect.Bottom}, true);
        draw->AddRectFilled({rect.Left, rect.Top}, {rect.Right, rect.Bottom}, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
        const TimelineTick last = XToTick(rect.Right, rect.Left);
        const bool bFrames = m_PixelsPerSecond >= 260.0f;
        const TimelineTick unit = bFrames ? state.Model.GetTicksPerFrame() : TimelineTicksPerSecond;
        const char* format = bFrames ? "%lldコマ" : "%lld秒";
        char label[64];
        std::snprintf(label, sizeof(label), format, static_cast<long long>(last / unit));
        const float width = std::max(58.0f, ImGui::CalcTextSize(label).x + 14.0f);
        const float unitWidth = static_cast<float>(TimelineTicksToSeconds(unit) * m_PixelsPerSecond);
        const TimelineTick step = RulerStep(unitWidth, width) * unit;
        const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
        for (TimelineTick tick = m_ViewStartTick / step * step; tick <= last; tick += step)
        {
            const float x = TickToX(tick, rect.Left);
            draw->AddLine({x, rect.Bottom - 7.0f}, {x, rect.Bottom}, color);
            std::snprintf(label, sizeof(label), format, static_cast<long long>(tick / unit));
            draw->AddText({x + 4.0f, rect.Top + ImGui::GetStyle().FramePadding.y}, color, label);
        }
        DrawTimeLines(state, rect);
        draw->PopClipRect();
    }

    void CutsceneEditorTimelinePanel::DrawLane(CutsceneEditorState& state, const Row& row, const LaneRect& rect)
    {
        const auto& timeline = state.Model.GetTimeline();
        const auto& track = timeline.Tracks[row.Channel.TrackIndex];
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 min{rect.Left, rect.Top};
        const ImVec2 max{rect.Right, rect.Bottom};
        draw->PushClipRect(min, max, true);
        draw->AddRectFilled(min, max, ImGui::TableGetRowIndex() % 2 == 0 ?
            IM_COL32(38, 43, 53, 255) : IM_COL32(47, 53, 64, 255));

        const float textY = rect.Top + ImGui::GetStyle().FramePadding.y;
        const auto band = [&](TimelineTick start, TimelineTick end, ImU32 color, const char* name = nullptr)
        {
            const float x = TickToX(start, rect.Left);
            const float left = std::max(rect.Left, x);
            const float right = std::min(rect.Right, std::max(x + 2.0f, TickToX(end, rect.Left)));
            if (right <= left)
            {
                return;
            }
            draw->AddRectFilled({left, rect.Top + 2.0f}, {right, rect.Bottom - 2.0f}, color, 3.0f);
            if (name && right - left > 6.0f)
            {
                draw->PushClipRect({left, rect.Top}, {right, rect.Bottom}, true);
                draw->AddText({left + 3.0f, textY}, IM_COL32_WHITE, name);
                draw->PopClipRect();
            }
        };
        float labelEnd = rect.Left;
        const auto mark = [&](TimelineTick tick, const char* name = nullptr)
        {
            const float x = TickToX(tick, rect.Left);
            if (x < rect.Left || x >= rect.Right)
            {
                return;
            }
            draw->AddLine({x, rect.Top + 3.0f}, {x, rect.Bottom - 3.0f}, IM_COL32(255, 193, 84, 255), 2.0f);
            if (name && x >= labelEnd)
            {
                draw->AddText({x + 4.0f, textY}, IM_COL32_WHITE, name);
                labelEnd = x + ImGui::CalcTextSize(name).x + 8.0f;
            }
        };

        if (row.Kind == RowKind::Shot)
        {
            const auto& shot = track.Camera.Shots[row.Channel.ShotIndex];
            band(shot.Start, shot.End, IM_COL32(57, 111, 166, 255));
        }
        else if (row.Kind == RowKind::Track)
        {
            switch (track.Kind)
            {
            case TimelineTrackKind::Animation:
                for (const auto& clip : track.Animation.Clips)
                {
                    band(clip.Start, clip.End, IM_COL32(42, 125, 113, 255), clip.Clip.c_str());
                }
                break;
            case TimelineTrackKind::Audio:
                // 音には長さの情報がないので、再生を始める 1 フレームを示す。
                for (const auto& cue : track.Audio.Cues)
                {
                    band(cue.Tick, cue.Tick + state.Model.GetTicksPerFrame(), IM_COL32(145, 111, 196, 255));
                }
                break;
            case TimelineTrackKind::Subtitle:
                for (const auto& cue : track.Subtitle.Cues)
                {
                    band(cue.Tick, cue.Tick + cue.Duration, IM_COL32(138, 101, 50, 255), cue.TextId.c_str());
                }
                break;
            case TimelineTrackKind::VideoClip:
                for (const auto& clip : track.Video.Clips)
                {
                    band(clip.Start, clip.End, IM_COL32(167, 65, 91, 255), clip.Video.c_str());
                }
                break;
            case TimelineTrackKind::Event:
                for (const auto& event : track.Event.Events)
                {
                    mark(event.Tick, event.Name.c_str());
                }
                break;
            case TimelineTrackKind::Control:
                for (const auto& op : track.Control.Ops)
                {
                    mark(op.Tick);
                }
                for (const auto& label : track.Control.Labels)
                {
                    mark(label.Tick);
                }
                break;
            case TimelineTrackKind::Lifecycle:
                for (const auto& key : track.Lifecycle.Keys)
                {
                    mark(key.Tick);
                }
                break;
            default:
                break;
            }
        }
        else
        {
            DrawChannelKeys(state, row, rect);
        }
        if (state.TrackFlags[row.Channel.TrackIndex].bLocked)
        {
            draw->AddRectFilled(min, max, IM_COL32(0, 0, 0, 105));
        }
        DrawTimeLines(state, rect);
        draw->PopClipRect();
    }

    void CutsceneEditorTimelinePanel::DrawChannelKeys(CutsceneEditorState& state, const Row& row, const LaneRect& rect)
    {
        constexpr float radius = 5.0f;
        const float y = (rect.Top + rect.Bottom) * 0.5f;
        const bool bLocked = state.TrackFlags[row.Channel.TrackIndex].bLocked;
        auto& model = state.Model;
        model.CollectKeyTicks(row.Channel, m_KeyTicks);

        // 左ボタンだけを行で受け取り、ひし形が重なる場合は中心が最も近いキーを選ぶ。
        ImGui::PushID(ImGui::TableGetRowIndex());
        ImGui::InvisibleButton("##keys", {rect.Right - rect.Left, rect.Bottom - rect.Top}, ImGuiButtonFlags_MouseButtonLeft);
        ImGui::PopID();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
        {
            const auto& io = ImGui::GetIO();
            float nearest = radius - std::abs(io.MousePos.y - y);
            TimelineKeyRef hit;
            for (const auto tick : m_KeyTicks)
            {
                const float x = TickToX(tick, rect.Left);
                const float distance = std::abs(io.MousePos.x - x);
                if (x >= rect.Left && x < rect.Right && distance <= nearest)
                {
                    hit = {row.Channel, tick};
                    nearest = distance;
                }
            }

            if (hit.Channel.TrackIndex >= 0)
            {
                if (!bLocked)
                {
                    PressKey(state, hit);
                }
            }
            else if (!IsCutsceneEditorCtrlDown())
            {
                model.ClearSelection();
            }
        }

        auto* draw = ImGui::GetWindowDrawList();
        for (const auto tick : m_KeyTicks)
        {
            const bool bSelected = !bLocked && model.IsKeySelected({row.Channel, tick});
            const bool bPreview = bSelected && m_KeyDrag.bDragging;
            const auto position = bPreview && m_KeyDrag.Delta != 0 ? model.SnapTick(tick + m_KeyDrag.Delta) : tick;
            const float x = TickToX(position, rect.Left);
            if (x < rect.Left || x >= rect.Right)
            {
                continue;
            }
            const int alpha = bPreview ? 145 : 255;
            const ImU32 fill = bSelected ? IM_COL32(255, 182, 52, alpha) : IM_COL32(168, 198, 225, alpha);
            const ImU32 edge = bSelected ? IM_COL32(255, 246, 200, alpha) : IM_COL32(19, 27, 39, alpha);
            const ImVec2 top{x, y - radius}, right{x + radius, y}, bottom{x, y + radius}, left{x - radius, y};
            draw->AddQuadFilled(top, right, bottom, left, fill);
            draw->AddQuad(top, right, bottom, left, edge);
        }
    }

    void CutsceneEditorTimelinePanel::PressKey(CutsceneEditorState& state, const TimelineKeyRef& key)
    {
        auto& model = state.Model;
        const bool bSelected = model.IsKeySelected(key);
        if (IsCutsceneEditorCtrlDown())
        {
            if (bSelected)
            {
                model.DeselectKey(key);
                return;
            }
            model.SelectKey(key, true);
        }
        else
        {
            state.SelectedTrack = key.Channel.TrackIndex;
            // 複数選択をまとめて動かせるよう、単独選択への切り替えはクリックと分かってから行う。
            if (bSelected && model.GetSelection().size() > 1)
            {
                m_KeyDrag.bSelectOnRelease = true;
            }
            else
            {
                model.ClearSelection();
                model.SelectKey(key, false);
            }
        }
        m_KeyDrag.Key = key;
    }

    void CutsceneEditorTimelinePanel::UpdateKeyDrag(CutsceneEditorState& state)
    {
        if (m_KeyDrag.Key.Channel.TrackIndex < 0)
        {
            return;
        }
        auto& model = state.Model;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || !model.IsKeySelected(m_KeyDrag.Key) ||
            state.TrackFlags[m_KeyDrag.Key.Channel.TrackIndex].bLocked || ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            m_KeyDrag = {};
            return;
        }

        // ImGui の閾値を超えてから、離したフレームも含めて押した位置からの差を使う。
        const auto delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
        if (m_KeyDrag.bDragging || ImGui::IsMouseDragging(ImGuiMouseButton_Left) || delta.x != 0.0f || delta.y != 0.0f)
        {
            m_KeyDrag.bDragging = true;
            m_KeyDrag.Delta = model.SnapTick(TimelineSecondsToTicks(static_cast<double>(delta.x) / m_PixelsPerSecond));
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            if (m_KeyDrag.Delta != 0)
            {
                DeselectLockedKeys(state);
                model.MoveKeys(m_KeyDrag.Delta);
            }
            else if (!m_KeyDrag.bDragging && m_KeyDrag.bSelectOnRelease)
            {
                model.ClearSelection();
                model.SelectKey(m_KeyDrag.Key, false);
            }
            m_KeyDrag = {};
        }
    }

    void CutsceneEditorTimelinePanel::Draw(CutsceneEditorState& state)
    {
        if (!state.bDocumentLoaded)
        {
            m_KeyDrag = {};
            return;
        }

        const auto& tracks = state.Model.GetTimeline().Tracks;
        if (state.TrackFlags.size() < tracks.size())
        {
            state.TrackFlags.resize(tracks.size());
        }
        UpdateKeyDrag(state);
        BuildRows(state.Model);

        // 上下の余白をなくし、隣り合うセルの再生ヘッドをつなぐ。
        const float height = ImGui::GetFrameHeight();
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, {ImGui::GetStyle().CellPadding.x, 0.0f});
        constexpr ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV;
        if (ImGui::BeginTable("##timelineTracks", 2, flags))
        {
            ImGui::TableSetupColumn("トラック", ImGuiTableColumnFlags_WidthFixed, 240.0f);
            ImGui::TableSetupColumn("レーン", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers, height);
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("トラック");
            ImGui::TableSetColumnIndex(1);
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            DrawRuler(state, {origin.x, origin.y, origin.x + width, origin.y + height});

            bool bTrackOpen = false;
            bool bShotOpen = false;
            for (size_t i = 0; i < m_Rows.size(); ++i)
            {
                const auto& row = m_Rows[i];
                const auto index = row.Channel.TrackIndex;
                const auto shotIndex = row.Channel.ShotIndex;
                if (row.Kind != RowKind::Track && !bTrackOpen)
                {
                    continue;
                }
                if (row.Kind == RowKind::Channel && shotIndex >= 0 && !bShotOpen)
                {
                    continue;
                }

                ImGui::TableNextRow(ImGuiTableRowFlags_None, height);
                ImGui::TableSetColumnIndex(0);
                if (row.Kind == RowKind::Track)
                {
                    const bool bHasChildren = i + 1 < m_Rows.size() && m_Rows[i + 1].Kind != RowKind::Track;
                    bTrackOpen = DrawTrack(state, index, row.Label, bHasChildren);
                }
                else
                {
                    const float indent = ImGui::GetTreeNodeToLabelSpacing();
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
                    if (row.Kind == RowKind::Shot)
                    {
                        const auto& shot = tracks[index].Camera.Shots[shotIndex];
                        ImGui::PushID(index);
                        ImGui::PushID(shotIndex);
                        bShotOpen = ImGui::TreeNodeEx("##shot", NodeFlags, "%s %d  [%.2f - %.2f]秒", row.Label,
                            shotIndex + 1, TimelineTicksToSeconds(shot.Start), TimelineTicksToSeconds(shot.End));
                        ImGui::PopID();
                        ImGui::PopID();
                    }
                    else
                    {
                        if (shotIndex >= 0)
                        {
                            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
                        }
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(row.Label);
                    }
                }

                if (ImGui::TableSetColumnIndex(1) && ImGui::IsRectVisible({width, height}))
                {
                    const ImVec2 pos = ImGui::GetCursorScreenPos();
                    DrawLane(state, row, {pos.x, pos.y, pos.x + width, pos.y + height});
                }
            }
            // トラックやショットの帯、最終行の下の空白も選択解除の対象にする。
            const auto& io = ImGui::GetIO();
            if (!IsCutsceneEditorCtrlDown() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered() &&
                ImGui::TableGetHoveredColumn() == 1 && io.MousePos.y >= origin.y + height && !ImGui::IsAnyItemActive())
            {
                state.Model.ClearSelection();
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();

        if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false) &&
            (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)))
        {
            m_KeyDrag = {};
            DeselectLockedKeys(state);
            state.Model.DeleteKeys();
        }

        if (m_KeyDrag.Key.Channel.TrackIndex >= 0)
        {
            state.bEditInProgress = true;
        }
    }
} // namespace Game::Cutscene

#endif

// カットシーンの編集画面を描き、操作の結果を共有状態に書き込む。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorView.h"
#include "Cutscene/CutsceneEditorImGuiInput.h"
#include "Cutscene/CutsceneEditorState.h"
#include "Cutscene/CutsceneEditorViewport.h"
#include "imgui.h"
#include <algorithm>

namespace Game::Cutscene
{
    namespace
    {
        using NorvesLib::Modules::Cinematic::TimelineTick;
        using NorvesLib::Modules::Cinematic::TimelineSecondsToTicks;
        using NorvesLib::Modules::Cinematic::TimelineTicksToSeconds;

        constexpr float InputWidth = 90.0f;

        // 直前の項目の右に、ラベルと操作部分が収まるときだけ同じ行に置く。
        void ContinueToolbar(const char* label, float controlWidth)
        {
            const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            const float left = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
            if (left + controlWidth + ImGui::CalcTextSize(label, nullptr, true).x <= right)
            {
                ImGui::SameLine();
            }
        }

        bool ToolbarButton(const char* label, bool bEnabled = true)
        {
            ContinueToolbar(label, 2.0f * ImGui::GetStyle().FramePadding.x);
            ImGui::BeginDisabled(!bEnabled);
            const bool bPressed = ImGui::Button(label);
            ImGui::EndDisabled();
            return bPressed;
        }

        bool ToolbarCheckbox(const char* label, bool& value)
        {
            ContinueToolbar(label, ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
            return ImGui::Checkbox(label, &value);
        }

        bool InputTime(const char* label, ImGuiDataType type, void* value, const char* format = nullptr)
        {
            ContinueToolbar(label, InputWidth + ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::SetNextItemWidth(InputWidth);
            // 入力中は再生ヘッドを動かさず、Enter または編集後のフォーカス移動で確定する。
            return ImGui::InputScalar(label, type, value, nullptr, nullptr, format, ImGuiInputTextFlags_EnterReturnsTrue) ||
                   (ImGui::IsItemDeactivatedAfterEdit() && !ImGui::IsKeyPressed(ImGuiKey_Escape));
        }

        TimelineTick FrameToTick(TimelineTick frame, TimelineTick step, TimelineTick duration)
        {
            // 大きなフレーム番号を掛ける前に上限を判定する。
            if (frame > duration / step)
                return duration;
            return std::max<TimelineTick>(0, frame) * step;
        }

        void DrawPlayback(CutsceneEditorState& state, TimelineTick step, TimelineTick duration)
        {
            ImGui::BeginDisabled(!state.bDocumentLoaded || state.PlayerStatus != CutsceneEditorPlayerStatus::Ready);
            if (ImGui::Button(state.bPlaying ? "一時停止###play" : "再生###play"))
                state.bPlaying = !state.bPlaying;
            ImGui::EndDisabled();

            const auto seek = [&](TimelineTick tick)
            {
                state.Playhead = std::clamp<TimelineTick>(tick, 0, duration);
                state.bPlaying = false;
            };
            if (ToolbarButton("-1 フレーム##prev"))
                seek(state.Playhead - step);
            if (ToolbarButton("+1 フレーム##next"))
                seek(state.Playhead + step);

            TimelineTick frame = state.Playhead / step;
            if (InputTime("フレーム##frame", ImGuiDataType_S64, &frame))
                seek(FrameToTick(frame, step, duration));
            double seconds = TimelineTicksToSeconds(state.Playhead);
            if (InputTime("秒##seconds", ImGuiDataType_Double, &seconds, "%.6f"))
                seek(TimelineSecondsToTicks(seconds));
            TimelineTick tick = state.Playhead;
            if (InputTime("tick##tick", ImGuiDataType_S64, &tick))
                seek(tick);
        }

        void DrawLoop(CutsceneEditorState& state, TimelineTick step, TimelineTick duration)
        {
            // 最後のフレームが途中で終わる場合も、終了位置には文書の末尾を指定できる。
            ImGui::BeginDisabled(duration == 0);
            ToolbarCheckbox("ループ##loop", state.bLoop);
            if (duration > 0 && (state.LoopStart < 0 || state.LoopStart >= state.LoopEnd || state.LoopEnd > duration))
            {
                state.LoopStart = 0;
                state.LoopEnd = duration;
            }
            TimelineTick start = state.LoopStart / step;
            if (InputTime("開始(フレーム)##loopStart", ImGuiDataType_S64, &start))
            {
                const TimelineTick lastStart = (state.LoopEnd - 1) / step;
                state.LoopStart = FrameToTick(std::min(start, lastStart), step, duration);
            }
            TimelineTick end = state.LoopEnd / step + (state.LoopEnd % step != 0 ? 1 : 0);
            if (InputTime("終了(フレーム)##loopEnd", ImGuiDataType_S64, &end))
            {
                const TimelineTick firstEnd = state.LoopStart / step + 1;
                state.LoopEnd = FrameToTick(std::max(end, firstEnd), step, duration);
            }
            ImGui::EndDisabled();
        }

        const char* PlayerStatusText(CutsceneEditorPlayerStatus status)
        {
            switch (status)
            {
            case CutsceneEditorPlayerStatus::NotLoaded: return "読み込み前";
            case CutsceneEditorPlayerStatus::Preparing: return "準備中";
            case CutsceneEditorPlayerStatus::Ready: return "準備済み";
            case CutsceneEditorPlayerStatus::Failed: return "失敗";
            }
            return "";
        }

        void DrawStatus(const CutsceneEditorState& state)
        {
            ImGui::TextWrapped("%s%s  |  %s  |  %s", state.FilePath.c_str(), state.Model.IsDirty() ? " *" : "",
                               PlayerStatusText(state.PlayerStatus), state.StatusMessage.c_str());
            if (state.bExternalChangePending)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.2f, 1.0f));
                ImGui::TextWrapped("外部でファイルが変わりました。未保存の編集があるので取り込んでいません(再読込で取り込めます)");
                ImGui::PopStyleColor();
            }
        }
    } // namespace

    CutsceneEditorView::CutsceneEditorView(CutsceneEditorState& state, CutsceneEditorViewport& viewport)
        : m_State(state), m_Viewport(viewport)
    {
    }

    void CutsceneEditorView::DrawToolbar()
    {
        auto& model = m_State.Model;
        const TimelineTick step = model.GetTicksPerFrame();
        const TimelineTick duration = std::max<TimelineTick>(0, model.GetTimeline().Duration);
        DrawPlayback(m_State, step, duration);
        DrawLoop(m_State, step, duration);

        bool bSnap = model.GetSettings().bSnapToFrame;
        if (ToolbarCheckbox("スナップ##snap", bSnap))
            model.SetSnapToFrame(bSnap);

        const auto& io = ImGui::GetIO();
        const bool bShortcut = IsCutsceneEditorCtrlDown() && !io.WantTextInput &&
                               ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
        if (ToolbarButton("元に戻す##undo", model.CanUndo()) ||
            (bShortcut && model.CanUndo() && ImGui::IsKeyPressed(ImGuiKey_Z)))
            model.Undo();
        if (ToolbarButton("やり直す##redo", model.CanRedo()) ||
            (bShortcut && model.CanRedo() && ImGui::IsKeyPressed(ImGuiKey_Y)))
            model.Redo();

        if (ToolbarButton(model.IsDirty() ? "保存*###save" : "保存###save"))
        {
            if (m_State.bExternalChangePending)
                m_Confirmation = Confirmation::Overwrite;
            else
                m_State.bRequestSave = true;
        }
        DrawReloadButton();
        ToolbarCheckbox("カメラ越しに見る##lookThrough", m_State.bLookThroughCamera);
    }

    void CutsceneEditorView::DrawReloadButton()
    {
        constexpr const char* label = "再読込##reload";
        if (m_State.bDocumentLoaded)
            ContinueToolbar(label, 2.0f * ImGui::GetStyle().FramePadding.x);
        if (ImGui::Button(label))
        {
            if (m_State.Model.IsDirty())
                m_Confirmation = Confirmation::Reload;
            else
                m_State.bRequestReloadDiscard = true;
        }
    }

    void CutsceneEditorView::DrawConfirmation()
    {
        if (m_Confirmation == Confirmation::None)
            return;

        constexpr const char* popup = "確認###CutsceneConfirmation";
        if (!ImGui::IsPopupOpen(popup))
            ImGui::OpenPopup(popup);
        if (!ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;

        bool bDone = false;
        if (m_Confirmation == Confirmation::Close)
        {
            ImGui::TextUnformatted("未保存の編集があります");
            if (ImGui::Button("保存して閉じる##saveClose"))
            {
                if (m_State.bExternalChangePending)
                {
                    // 上書きが確定するまでは閉じる依頼も出さない。
                    m_Confirmation = Confirmation::OverwriteAndClose;
                }
                else
                {
                    m_State.bRequestSave = true;
                    m_State.bRequestClose = true;
                    bDone = true;
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("保存せずに閉じる##discardClose"))
            {
                m_State.bRequestClose = true;
                bDone = true;
            }
        }
        else if (m_Confirmation == Confirmation::Reload)
        {
            ImGui::TextUnformatted("未保存の編集を捨てて読み直しますか");
            if (ImGui::Button("捨てて読み直す##discardReload"))
            {
                m_State.bRequestReloadDiscard = true;
                bDone = true;
            }
        }
        else
        {
            ImGui::TextUnformatted("外部の変更を上書きして保存しますか");
            if (ImGui::Button("上書きして保存##overwrite"))
            {
                m_State.bRequestSave = true;
                if (m_Confirmation == Confirmation::OverwriteAndClose)
                    m_State.bRequestClose = true;
                bDone = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("やめる##cancel") || bDone)
        {
            m_Confirmation = Confirmation::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void CutsceneEditorView::DrawPanels()
    {
        constexpr float InspectorWidth = 340.0f;
        constexpr float ListsHeight = 170.0f;
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const ImVec2 spacing = ImGui::GetStyle().ItemSpacing;
        const float height = std::max(1.0f, available.y - ListsHeight - spacing.y);
        const float width = std::max(1.0f, available.x - InspectorWidth - spacing.x);
        if (ImGui::BeginChild("##timeline", ImVec2(width, height), ImGuiChildFlags_Borders))
            m_Timeline.Draw(m_State);
        ImGui::EndChild();

        ImGui::SameLine();
        if (ImGui::BeginChild("##inspector", ImVec2(InspectorWidth, height), ImGuiChildFlags_Borders))
        {
            m_Inspector.Draw(m_State);
            ImGui::Separator();
            m_Viewport.DrawImGui(m_State);
        }
        ImGui::EndChild();

        if (ImGui::BeginChild("##lists", ImVec2(0.0f, ListsHeight), ImGuiChildFlags_Borders))
            m_Inspector.DrawLists(m_State);
        ImGui::EndChild();
    }

    void CutsceneEditorView::OnImGui()
    {
        const auto& io = ImGui::GetIO();
        m_State.bEditInProgress = false;
        m_State.bImGuiWantsMouse = io.WantCaptureMouse;
        m_State.bImGuiWantsKeyboard = io.WantCaptureKeyboard;

        bool bOpen = true;
        ImGui::SetNextWindowSize(ImVec2(1280, 560), ImGuiCond_FirstUseEver);
        const bool bVisible = ImGui::Begin("カットシーンの編集###CutsceneEditor", &bOpen);
        if (!bOpen)
        {
            if (m_State.Model.IsDirty())
            {
                m_Confirmation = Confirmation::Close;
                // 折りたたんだまま閉じた場合も、次のフレームで確認を表示する。
                if (!bVisible)
                    ImGui::SetWindowCollapsed(false);
            }
            else
            {
                m_State.bRequestClose = true;
            }
        }
        if (!bVisible)
        {
            ImGui::End();
            return;
        }

        if (m_State.bDocumentLoaded)
        {
            DrawToolbar();
            DrawStatus(m_State);
            DrawPanels();
        }
        else
        {
            DrawStatus(m_State);
            DrawReloadButton();
            const auto& diagnostics = m_State.LoadDiagnostics;
            for (size_t i = 0; i < diagnostics.Entries.size(); ++i)
                ImGui::TextWrapped("%s", diagnostics.FormatLine(i).c_str());
        }
        DrawConfirmation();
        ImGui::End();
    }
} // namespace Game::Cutscene

#endif

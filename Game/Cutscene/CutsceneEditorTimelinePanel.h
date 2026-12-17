// タイムラインの描画と編集の窓口を宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "Cinematic/TimelineEditModel.h"

namespace Game::Cutscene
{
    struct CutsceneEditorState;

    class CutsceneEditorTimelinePanel
    {
    public:
        /// トラックの木と時間軸を描き、トラックの設定、再生位置、キーを編集する。
        void Draw(CutsceneEditorState& state);

    private:
        using TimelineTick = NorvesLib::Modules::Cinematic::TimelineTick;
        using TimelineKeyRef = NorvesLib::Modules::Cinematic::TimelineKeyRef;

        enum class RowKind { Track, Shot, Channel };

        struct Row
        {
            RowKind Kind;
            // 親の行でもトラックとショットの添字を使う。チャンネルの種類は子の行だけで使う。
            NorvesLib::Modules::Cinematic::TimelineChannelRef Channel;
            const char* Label;
        };

        struct LaneRect
        {
            float Left;
            float Top;
            float Right;
            float Bottom;
        };

        struct KeyDrag
        {
            // トラックの添字が負ならキーを押していない。
            TimelineKeyRef Key;
            TimelineTick Delta = 0;
            bool bDragging = false;
            bool bSelectOnRelease = false;
        };

        void BuildRows(const NorvesLib::Modules::Cinematic::TimelineEditModel& model);
        [[nodiscard]] float TickToX(TimelineTick tick, float left) const;
        [[nodiscard]] TimelineTick XToTick(float x, float left) const;
        void DrawRuler(CutsceneEditorState& state, const LaneRect& rect);
        void DrawLane(CutsceneEditorState& state, const Row& row, const LaneRect& rect);
        void DrawChannelKeys(CutsceneEditorState& state, const Row& row, const LaneRect& laneRect);
        void PressKey(CutsceneEditorState& state, const TimelineKeyRef& key);
        void UpdateKeyDrag(CutsceneEditorState& state);
        void DrawTimeLines(const CutsceneEditorState& state, const LaneRect& rect) const;

        NorvesLib::Core::Container::VariableArray<Row> m_Rows;
        NorvesLib::Core::Container::VariableArray<TimelineTick> m_KeyTicks;
        KeyDrag m_KeyDrag;
        float m_PixelsPerSecond = 120.0f;
        TimelineTick m_ViewStartTick = 0;
        bool m_bScrubbing = false;
        bool m_bPanning = false;
    };
} // namespace Game::Cutscene

#endif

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
        /// トラックの木と時間軸を描き、トラックの設定と再生位置を更新する。
        void Draw(CutsceneEditorState& state);

    private:
        using TimelineTick = NorvesLib::Modules::Cinematic::TimelineTick;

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

        void BuildRows(const NorvesLib::Modules::Cinematic::TimelineEditModel& model);
        [[nodiscard]] float TickToX(TimelineTick tick, float left) const;
        [[nodiscard]] TimelineTick XToTick(float x, float left) const;
        void DrawRuler(CutsceneEditorState& state, const LaneRect& rect);
        void DrawLane(CutsceneEditorState& state, const Row& row, const LaneRect& rect);
        void DrawChannelKeys(CutsceneEditorState& state, const Row& row, const LaneRect& laneRect);
        void DrawTimeLines(const CutsceneEditorState& state, const LaneRect& rect) const;

        NorvesLib::Core::Container::VariableArray<Row> m_Rows;
        float m_PixelsPerSecond = 120.0f;
        TimelineTick m_ViewStartTick = 0;
        bool m_bScrubbing = false;
        bool m_bPanning = false;
    };
} // namespace Game::Cutscene

#endif

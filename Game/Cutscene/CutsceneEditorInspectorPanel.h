// 選択内容の編集とイベントや診断の一覧を描く窓口を宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "Cinematic/TimelineEditModel.h"
#include "Cinematic/TimelineEvaluator.h"

namespace Game::Cutscene
{
    struct CutsceneEditorState;

    class CutsceneEditorInspectorPanel
    {
    public:
        /// 右に選んだキーと選んだトラックのクリップを描く。
        void Draw(CutsceneEditorState& state);
        /// 下にイベントと読み込み時や編集中の診断を一覧で描く。
        void DrawLists(CutsceneEditorState& state);

    private:
        struct ClipRange
        {
            float Start;
            float End;
            float Rate;
        };

        void DrawKeys(CutsceneEditorState& state);
        void DrawClips(CutsceneEditorState& state);

        // ドラッグ中は文書を書き換えず、編集を終えたときだけモデルに渡す。
        uint64_t m_EditRevision = 0;
        NorvesLib::Modules::Cinematic::TimelineKeyRef m_Key;
        float m_Value[3]{};
        bool m_bBool = false;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Modules::Cinematic::TimelineTick> m_KeyTicks;
        bool m_bPrevBezier = false;
        float m_TangentIn[2]{};
        float m_TangentOut[2]{};
        int32_t m_ClipTrack = -1;
        NorvesLib::Core::Container::VariableArray<ClipRange> m_ClipRanges;

        // 文書の版ごとにイベントの表示順を記録する。
        uint64_t m_EventRevision = UINT64_MAX;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Modules::Cinematic::TimelineEventRef> m_Events;
    };
} // namespace Game::Cutscene

#endif

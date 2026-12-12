// カットシーンの連番を書き出す範囲と、各フレームの時刻やカットの位置を定める。
#pragma once

#include "Cinematic/Timeline.h"

namespace NorvesLib::Modules::Cinematic
{
    /// 連番のフレームの範囲。両端を含む。
    struct CutsceneSequenceRange
    {
        int64_t First = 0;
        int64_t Last = -1;

        [[nodiscard]] int64_t GetCount() const { return Last < First ? 0 : Last - First + 1; }
    };

    /// タイムラインを一定のフレームレートで連続再生したときの書き出し計画。
    /// 作成時にカットの位置まで確定し、タイムラインへの参照は保持しない。
    class CutsceneSequencePlan
    {
    public:
        /// frameRate が 0 なら timeline.FrameRate を使う。採用する値が 48000 を割り切る正の整数でないか、
        /// Duration が負なら false を返し、outError があれば理由を書き込む。
        [[nodiscard]] static bool TryCreate(const Timeline& timeline, uint32_t frameRate, CutsceneSequencePlan& outPlan,
                                            Core::Container::String* outError = nullptr);

        [[nodiscard]] uint32_t GetFrameRate() const { return m_FrameRate; }
        [[nodiscard]] TimelineTick GetTicksPerFrame() const { return m_TicksPerFrame; }
        [[nodiscard]] TimelineTick GetDuration() const { return m_Duration; }
        /// 再生が終わる tick は含めず、Duration より前に始まるフレームだけを数える。
        [[nodiscard]] int64_t GetFrameCount() const { return m_FrameCount; }

        /// 先行フレームには負の番号を使える。積が TimelineTick に収まる番号を指定する。
        [[nodiscard]] TimelineTick GetFrameTick(int64_t frame) const { return frame * m_TicksPerFrame; }
        /// プレイヤーに渡す時刻を 0 から Duration までの範囲に収める。
        [[nodiscard]] TimelineTick GetPlayerTick(int64_t frame) const;

        [[nodiscard]] CutsceneSequenceRange GetFullRange() const { return {0, m_FrameCount - 1}; }
        /// 0 ≤ first ≤ last < GetFrameCount() のときだけ outRange を更新する。
        [[nodiscard]] bool TrySliceRange(int64_t first, int64_t last, CutsceneSequenceRange& outRange) const;
        /// 動きぼけに使う直前の状態を得るため、書き出しの前に一度描くフレームの番号を返す。
        [[nodiscard]] int64_t GetPrerollFrame(const CutsceneSequenceRange& range) const { return range.First - 1; }

        /// 直前のフレームからカットで切り替わるフレームの番号を 1 から昇順に並べる。
        /// 実行時の状態で決まる制御トラックのジャンプや分岐は数えない。
        [[nodiscard]] const Core::Container::VariableArray<int64_t>& GetCutFrames() const { return m_CutFrames; }
        [[nodiscard]] bool IsCutFrame(int64_t frame) const;
        /// outFrames を空にしてから、範囲の両端を含めてカットの位置を昇順に入れる。
        void CollectCutFrames(const CutsceneSequenceRange& range, Core::Container::VariableArray<int64_t>& outFrames) const;

    private:
        uint32_t m_FrameRate = 0;
        TimelineTick m_TicksPerFrame = 0;
        TimelineTick m_Duration = 0;
        int64_t m_FrameCount = 0;
        Core::Container::VariableArray<int64_t> m_CutFrames;
    };
}

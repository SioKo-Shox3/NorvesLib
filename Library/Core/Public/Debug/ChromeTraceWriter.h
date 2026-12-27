#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Debug/FrameTimeline.h"

#include <cstdint>

namespace NorvesLib::Debug
{
    /**
     * @brief FrameTimeline の切り出しを Chrome trace の JSON(Perfetto・chrome://tracing で開ける)へ書く(開発ビルドだけ)
     *
     * CPU の区間は pid 1 のスレッドごとに ph:"X"(ts・dur はマイクロ秒)で、フレームの境目は ph:"i" で書く。
     * GPU の区間は絶対時刻を持たないので、長さはそのまま、位置は同じ描画パケットのフレーム番号の送信(RT.Submit)の時刻から
     * 並べ直して pid 2 に書く。
     */
    class ChromeTraceWriter
    {
    public:
        /** @brief 切り出しを Chrome trace の JSON の文字列にする。JSON を組み立てられなければ false */
        static bool WriteToString(const FrameTimelineSnapshot& snapshot, Core::Container::String& outJson);

        /** @brief 文字列にしてファイルへ書く(親のフォルダを作る)。失敗の理由を outError に入れる */
        static bool WriteToFile(const FrameTimelineSnapshot& snapshot, const Core::Container::String& path,
                                Core::Container::String* outError = nullptr);

        /** @brief timeline から range を切り出してファイルへ書く。書いた区間の数を outEventCount に入れる */
        static bool ExportRecent(const FrameTimeline& timeline, const FrameTimelineRange& range, const Core::Container::String& path,
                                 Core::Container::String* outError = nullptr, uint64_t* outEventCount = nullptr);
    };

} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS

#pragma once

#include "Video/IVideoDecoder.h"
#include "Video/VideoFrame.h"
#include "Container/FixedArray.h"
#include "Debug/DebugConfig.h"

namespace NorvesLib::Modules::Video
{
    class VideoFrameQueue final
    {
    public:
        /// 書き込み中の 1 枚。投入せずに破棄した場合も領域を返す。
        class WriteFrame final
        {
        public:
            WriteFrame() = default;
            WriteFrame(WriteFrame&&) noexcept = default;
            WriteFrame& operator=(WriteFrame&& other) noexcept;
            ~WriteFrame();

            explicit operator bool() const noexcept { return Core::Container::IsValid(m_Pool); }

            /// 書き込み先を使えるのは、このフレームを投入または破棄するまで。
            [[nodiscard]] VideoFrameTarget GetTarget() const noexcept;

        private:
            friend class VideoFrameQueue;
            Core::Container::TSharedPtr<Private::VideoFramePool> m_Pool;
            size_t m_Slot = 0;
        };

        VideoFrameQueue();
        VideoFrameQueue(const VideoFrameQueue&) = delete;
        VideoFrameQueue& operator=(const VideoFrameQueue&) = delete;
        ~VideoFrameQueue();

        /// 再生ごとに 1 回だけ初期化する。枚数は 4～6 に収める。停止後は初期化できない。
        [[nodiscard]] bool Initialize(const VideoFrameLayout& layout, size_t frameCount);

        /// 初期化済みで、書き込み用に借りられる空きが 1 枚もなければ true を返す。
        [[nodiscard]] bool IsFull() const;
        /// 復号スレッドで空きを待つ。停止または終端で空を返す。
        [[nodiscard]] WriteFrame AcquireWriteFrame();
        /// 成否にかかわらず書き込みを終える。表示時刻は厳密な昇順で渡す。
        [[nodiscard]] bool Enqueue(WriteFrame frame, uint64_t pts, int64_t presentationTimeNs);
        void SignalEndOfStream();

        /// 目標時刻までの最新の 1 枚を返す。空なら呼び手が直前の表示を保つ。
        [[nodiscard]] Core::Container::TSharedPtr<const VideoFrame> Advance(int64_t targetTimeNs);
        [[nodiscard]] bool IsDrained() const;
#if NORVES_BUILD_DEVELOPMENT
        [[nodiscard]] uint64_t GetDroppedFrameCount() const;
#endif
        /// 待機を解除して未表示分を手放す。復号スレッドが終了してから待ち行列を破棄する。
        void Stop();

    private:
        friend struct Private::VideoFramePool;
        static constexpr size_t MaxFrames = 6;
        using FrameList = Core::Container::FixedArray<Core::Container::TSharedPtr<const VideoFrame>, MaxFrames>;

        // フレームから置き場への参照が循環しないよう、待ち行列は置き場の外に持つ。
        Core::Container::TSharedPtr<Private::VideoFramePool> m_Pool;
        FrameList m_Pending;
        size_t m_Head = 0;
        size_t m_Count = 0;
        int64_t m_LastTimeNs = 0;
        int64_t m_TargetTimeNs = 0;
        bool m_bHasLastTime = false;
        bool m_bHasTarget = false;
#if NORVES_BUILD_DEVELOPMENT
        uint64_t m_DroppedFrames = 0;
#endif
    };
} // namespace NorvesLib::Modules::Video

#pragma once

#include "Video/VideoTypes.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"

namespace NorvesLib::Modules::Video
{
    namespace Private
    {
        struct VideoFramePool;
    } // namespace Private

    struct VideoFrameTarget;

    /// 復号済みの 1 枚。各面の標本は下位 10 ビットに格納する。
    /// 画素を読む間は、どのスレッドでも TSharedPtr<const VideoFrame> を保持する。
    class VideoFrame final
    {
    public:
        ~VideoFrame();
        VideoFrame(const VideoFrame&) = delete;
        VideoFrame& operator=(const VideoFrame&) = delete;
        VideoFrame(VideoFrame&&) = delete;
        VideoFrame& operator=(VideoFrame&&) = delete;

        const uint64_t Pts;
        const int64_t PresentationTimeNs;
        const VideoFrameLayout Layout;
        const Core::Container::Span<const uint16_t> Y;
        const Core::Container::Span<const uint16_t> U;
        const Core::Container::Span<const uint16_t> V;

    private:
        friend class VideoFrameQueue;

        VideoFrame(Core::Container::TSharedPtr<Private::VideoFramePool> pool, size_t slot,
                   const VideoFrameTarget& target, uint64_t pts, int64_t presentationTimeNs) noexcept;

        Core::Container::TSharedPtr<Private::VideoFramePool> m_Pool;
        size_t m_Slot;
    };
} // namespace NorvesLib::Modules::Video

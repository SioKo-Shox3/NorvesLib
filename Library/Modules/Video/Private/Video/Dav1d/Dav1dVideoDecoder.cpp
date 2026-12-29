#include "Video/Dav1dVideoDecoder.h"

#include "Thread/Thread.h"

#include <dav1d/dav1d.h>
#include <algorithm>
#include <cstring>

namespace NorvesLib::Modules::Video
{
    namespace
    {
        namespace Format = Core::Asset::CookedVideoFormatV0;

        bool HasCapacity(Core::Container::Span<uint16_t> samples, const VideoPlaneLayout& plane)
        {
            return samples.data() != nullptr && samples.size() >= static_cast<size_t>(plane.StrideSamples) * plane.Height;
        }

        void CopyPlane(const void* source, ptrdiff_t strideBytes, Core::Container::Span<uint16_t> destination,
                       const VideoPlaneLayout& plane)
        {
            const auto* bytes = static_cast<const uint8_t*>(source);
            for (uint32_t y = 0; y < plane.Height; ++y)
            {
                const auto* row = bytes + static_cast<ptrdiff_t>(y) * strideBytes;
                auto* output = destination.data() + static_cast<size_t>(y) * plane.StrideSamples;
                std::memcpy(output, row, plane.Width * sizeof(uint16_t));
            }
        }

        class Dav1dVideoDecoder final : public IVideoDecoder
        {
        public:
            explicit Dav1dVideoDecoder(const VideoDecoderOptions& options)
                : m_ThreadCount(options.ThreadCount)
            {
            }

            Dav1dVideoDecoder(const Dav1dVideoDecoder&) = delete;
            Dav1dVideoDecoder& operator=(const Dav1dVideoDecoder&) = delete;

            ~Dav1dVideoDecoder() override
            {
                if (m_Context)
                {
                    dav1d_close(&m_Context);
                }
            }

            bool Open(const VideoStreamFormat& format) override
            {
                if (m_Context || m_bFailed || m_ThreadCount > DAV1D_MAX_THREADS ||
                    format.CodecFourCC != Format::CodecFourCC || format.BitDepth != Format::BitDepth ||
                    format.FpsNumerator == 0 || format.FpsDenominator == 0 ||
                    format.FrameCount == 0 || format.FrameCount > Format::MaxFrameCount ||
                    !TryMakeVideoFrameLayout(format.Width, format.Height, m_Layout))
                {
                    return false;
                }

                const uint32_t threads = m_ThreadCount != 0 ? m_ThreadCount :
                    std::clamp<uint32_t>(Thread::Thread::GetHardwareConcurrency() / 2, 1, DAV1D_MAX_THREADS);
                Dav1dSettings settings{};
                dav1d_default_settings(&settings);
                settings.n_threads = static_cast<int>(threads);
                // dav1d 1.5.5 では複数フレームの並列復号中にエラーが起きると、待機が終わらないことがある。
                settings.max_frame_delay = 1;
                settings.all_layers = 0;
                settings.operating_point = 0;
                settings.apply_grain = 1;
                settings.frame_size_limit = format.Width * format.Height;
                settings.logger.callback = nullptr;
                return dav1d_open(&m_Context, &settings) == 0;
            }

            VideoDecodeStatus SubmitPacket(Core::Container::Span<const uint8_t> packet, uint64_t pts) override
            {
                if (m_bFailed || !m_Context || m_bEndOfStream || packet.empty() || !packet.data() || pts > INT64_MAX)
                {
                    return Fail();
                }

                Dav1dData data{};
                auto* bytes = dav1d_data_create(&data, packet.size());
                if (!bytes)
                {
                    return Fail();
                }
                std::memcpy(bytes, packet.data(), packet.size());
                data.m.timestamp = static_cast<int64_t>(pts);

                const int result = dav1d_send_data(m_Context, &data);
                if (result < 0)
                {
                    // 受理されなかったデータの所有権は呼び出し側に残る。
                    dav1d_data_unref(&data);
                    return result == DAV1D_ERR(EAGAIN) ? VideoDecodeStatus::NeedOutput : Fail();
                }
                return VideoDecodeStatus::Success;
            }

            void SignalEndOfStream() override
            {
                m_bEndOfStream = true;
            }

            VideoDecodeStatus ReceiveFrame(const VideoFrameTarget& target, uint64_t& outPts) override
            {
                if (m_bFailed || !m_Context)
                {
                    return Fail();
                }

                Dav1dPicture picture{};
                const int result = dav1d_get_picture(m_Context, &picture);
                if (result == DAV1D_ERR(EAGAIN))
                {
                    return m_bEndOfStream ? VideoDecodeStatus::EndOfStream : VideoDecodeStatus::NeedInput;
                }
                if (result < 0)
                {
                    return Fail();
                }

                const bool copied = CopyPicture(picture, target, outPts);
                dav1d_picture_unref(&picture);
                return copied ? VideoDecodeStatus::Success : Fail();
            }

        private:
            VideoDecodeStatus Fail()
            {
                m_bFailed = true;
                return VideoDecodeStatus::Error;
            }

            bool CopyPicture(const Dav1dPicture& picture, const VideoFrameTarget& target, uint64_t& outPts) const
            {
                const auto& p = picture.p;
                if (picture.m.timestamp < 0 || p.bpc != Format::BitDepth || p.layout != DAV1D_PIXEL_LAYOUT_I420 ||
                    p.w != static_cast<int>(m_Layout.Y.Width) || p.h != static_cast<int>(m_Layout.Y.Height) ||
                    !picture.frame_hdr || picture.frame_hdr->render_width != p.w || picture.frame_hdr->render_height != p.h ||
                    target.Layout != m_Layout || !HasCapacity(target.Y, m_Layout.Y) ||
                    !HasCapacity(target.U, m_Layout.U) || !HasCapacity(target.V, m_Layout.V))
                {
                    return false;
                }

                CopyPlane(picture.data[0], picture.stride[0], target.Y, m_Layout.Y);
                CopyPlane(picture.data[1], picture.stride[1], target.U, m_Layout.U);
                CopyPlane(picture.data[2], picture.stride[1], target.V, m_Layout.V);
                outPts = static_cast<uint64_t>(picture.m.timestamp);
                return true;
            }

            Dav1dContext* m_Context = nullptr;
            VideoFrameLayout m_Layout;
            const uint32_t m_ThreadCount;
            bool m_bEndOfStream = false;
            bool m_bFailed = false;
        };
    } // 無名名前空間

    Core::Container::TUniquePtr<IVideoDecoder> CreateDav1dVideoDecoder(const VideoDecoderOptions& options)
    {
        return Core::Container::MakeUnique<Dav1dVideoDecoder>(options);
    }
} // namespace NorvesLib::Modules::Video

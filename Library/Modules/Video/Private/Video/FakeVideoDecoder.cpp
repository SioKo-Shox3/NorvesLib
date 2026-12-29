#include "Video/FakeVideoDecoder.h"

#include <cstring>

namespace NorvesLib::Modules::Video
{
    namespace Private
    {
        static bool HasCapacity(Core::Container::Span<uint16_t> samples, const VideoPlaneLayout& plane)
        {
            return samples.data() != nullptr && samples.size() >= static_cast<size_t>(plane.StrideSamples) * plane.Height;
        }

        static void WritePattern(const VideoFrameTarget& target, uint64_t pts)
        {
            // 輝度は 64～940 の傾斜を横に移動させる。
            constexpr uint32_t levels = 940 - 64 + 1;
            const uint32_t phase = static_cast<uint32_t>(pts % levels);
            const auto& luma = target.Layout.Y;
            for (uint32_t x = 0; x < luma.Width; ++x)
            {
                target.Y[x] = static_cast<uint16_t>(64 + (x * levels / luma.Width + phase) % levels);
            }
            for (uint32_t y = 1; y < luma.Height; ++y)
            {
                const size_t row = static_cast<size_t>(y) * luma.StrideSamples;
                std::memcpy(target.Y.data() + row, target.Y.data(), luma.Width * sizeof(uint16_t));
            }

            // 左右で U、上下で V を変え、4 区画を色分けする。
            const auto& chroma = target.Layout.U;
            for (uint32_t y = 0; y < chroma.Height; ++y)
            {
                const size_t row = static_cast<size_t>(y) * chroma.StrideSamples;
                for (uint32_t x = 0; x < chroma.Width; ++x)
                {
                    target.U[row + x] = x < chroma.Width / 2 ? 320 : 704;
                    target.V[row + x] = y < chroma.Height / 2 ? 320 : 704;
                }
            }
        }

        class FakeVideoDecoder final : public IVideoDecoder
        {
        public:
            bool Open(const VideoStreamFormat& format) override
            {
                if (m_bOpen || format.CodecFourCC != Core::Asset::CookedVideoFormatV0::CodecFourCC ||
                    format.BitDepth != Core::Asset::CookedVideoFormatV0::BitDepth ||
                    format.FpsNumerator == 0 || format.FpsDenominator == 0 ||
                    format.FrameCount == 0 || format.FrameCount > Core::Asset::CookedVideoFormatV0::MaxFrameCount)
                {
                    return false;
                }

                m_bOpen = TryMakeVideoFrameLayout(format.Width, format.Height, m_Layout);
                return m_bOpen;
            }

            VideoDecodeStatus SubmitPacket(Core::Container::Span<const uint8_t> packet, uint64_t pts) override
            {
                if (!m_bOpen || m_bEndOfStream || packet.empty() || packet.data() == nullptr)
                {
                    return VideoDecodeStatus::Error;
                }
                if (m_bPending)
                {
                    return VideoDecodeStatus::NeedOutput;
                }

                m_PendingPts = pts;
                m_bPending = true;
                return VideoDecodeStatus::Success;
            }

            void SignalEndOfStream() override
            {
                m_bEndOfStream = true;
            }

            VideoDecodeStatus ReceiveFrame(const VideoFrameTarget& target, uint64_t& outPts) override
            {
                if (!m_bOpen)
                {
                    return VideoDecodeStatus::Error;
                }
                if (!m_bPending)
                {
                    return m_bEndOfStream ? VideoDecodeStatus::EndOfStream : VideoDecodeStatus::NeedInput;
                }
                if (target.Layout != m_Layout || !HasCapacity(target.Y, m_Layout.Y) ||
                    !HasCapacity(target.U, m_Layout.U) || !HasCapacity(target.V, m_Layout.V))
                {
                    return VideoDecodeStatus::Error;
                }

                WritePattern(target, m_PendingPts);
                outPts = m_PendingPts;
                m_bPending = false;
                return VideoDecodeStatus::Success;
            }

        private:
            VideoFrameLayout m_Layout;
            uint64_t m_PendingPts = 0;
            bool m_bOpen = false;
            bool m_bPending = false;
            bool m_bEndOfStream = false;
        };
    } // namespace Private

    Core::Container::TUniquePtr<IVideoDecoder> CreateFakeVideoDecoder(const VideoDecoderOptions&)
    {
        return Core::Container::MakeUnique<Private::FakeVideoDecoder>();
    }
} // namespace NorvesLib::Modules::Video

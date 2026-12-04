#include "Audio/AudioStreamFeeder.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Modules::Audio::Private
{
    bool AudioStreamFeeder::Initialize(Core::Container::TUniquePtr<IAudioDecoder> decoder, const AudioStreamFeederDesc& desc)
    {
        Reset();
        if (!decoder || decoder->HasFailed())
        {
            return false;
        }

        const auto info = decoder->GetInfo();
        if (info.ChannelCount != desc.ChannelCount || info.TotalFrames != desc.TotalFrames ||
            (desc.ChannelCount != 1 && desc.ChannelCount != 2) || desc.ChunkFrames == 0 || desc.StartFrame >= desc.TotalFrames)
        {
            return false;
        }
        if (desc.bLoop && (desc.LoopBeginFrame >= desc.LoopEndFrame || desc.LoopEndFrame > desc.TotalFrames ||
                           desc.StartFrame >= desc.LoopEndFrame))
        {
            return false;
        }

        const uint64_t sampleCount = static_cast<uint64_t>(desc.ChunkFrames) * desc.ChannelCount;
        if (sampleCount > m_Samples.max_size() || !decoder->SeekToFrame(desc.StartFrame))
        {
            return false;
        }
        m_Samples.resize(static_cast<size_t>(sampleCount));
        m_Decoder = std::move(decoder);
        m_Desc = desc;
        m_Position = desc.StartFrame;
        return true;
    }

    AudioStreamChunk AudioStreamFeeder::ProduceChunk()
    {
        if (IsFinished())
        {
            return {};
        }

        AudioStreamChunk chunk;
        uint32_t filled = 0;
        const uint64_t limit = m_Desc.bLoop ? m_Desc.LoopEndFrame : m_Desc.TotalFrames;
        while (filled < m_Desc.ChunkFrames)
        {
            if (m_Position == limit)
            {
                if (!m_Desc.bLoop)
                {
                    break;
                }
                if (!m_Decoder->SeekToFrame(m_Desc.LoopBeginFrame))
                {
                    chunk.bDecodeFailed = true;
                    break;
                }
                m_Position = m_Desc.LoopBeginFrame;
            }

            const auto want = static_cast<uint32_t>(std::min<uint64_t>(m_Desc.ChunkFrames - filled, limit - m_Position));
            auto* output = m_Samples.data() + static_cast<size_t>(filled) * m_Desc.ChannelCount;
            const uint32_t decoded = m_Decoder->DecodeFrames(output, want);
            filled += decoded;
            m_Position += decoded;
            if (m_Decoder->HasFailed() || decoded == 0)
            {
                chunk.bDecodeFailed = true;
                break;
            }
        }

        if (chunk.bDecodeFailed && filled == 0)
        {
            std::fill_n(m_Samples.data(), m_Desc.ChannelCount, int16_t{0});
            filled = 1;
        }
        const size_t byteCount = static_cast<size_t>(filled) * m_Desc.ChannelCount * sizeof(int16_t);
        chunk.Bytes = {reinterpret_cast<const uint8_t*>(m_Samples.data()), byteCount};
        chunk.FrameCount = filled;
        chunk.bEndOfStream = chunk.bDecodeFailed || (!m_Desc.bLoop && m_Position == m_Desc.TotalFrames);
        m_bFinished = chunk.bEndOfStream;
        return chunk;
    }

    bool AudioStreamFeeder::IsFinished() const noexcept
    {
        return !m_Decoder || m_bFinished;
    }

    uint64_t AudioStreamFeeder::GetNextSourceFrame() const noexcept
    {
        // 区間末尾でチャンクが埋まったときは、次の復号直前に行うシークの行き先を返す。
        return !IsFinished() && m_Desc.bLoop && m_Position == m_Desc.LoopEndFrame ? m_Desc.LoopBeginFrame : m_Position;
    }

    void AudioStreamFeeder::Reset() noexcept
    {
        m_Decoder.reset();
        Core::Container::VariableArray<int16_t>().swap(m_Samples);
        m_Desc = {};
        m_Position = 0;
        m_bFinished = false;
    }
}

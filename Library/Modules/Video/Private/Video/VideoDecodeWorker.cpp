#include "Video/VideoDecodeWorker.h"
#include "Video/VideoStreamReader.h"
#include "Asset/AssetSystem.h"
#include "Logging/LogMacros.h"

#include <utility>

namespace NorvesLib::Modules::Video::Private
{
    namespace Asset = Core::Asset;
    namespace Container = Core::Container;

    struct VideoDecodeWorker::Output
    {
        Container::Span<const Asset::CookedVideoFrame> Index;
        size_t NextIndex = 0;
        VideoFrameQueue::WriteFrame Frame;
        bool bReady = false;
    };

    VideoDecodeWorker::~VideoDecodeWorker()
    {
        RequestStop();
        Join();
    }

    bool VideoDecodeWorker::Start(VideoDecodeRequest&& request)
    {
        if (m_bStarted || m_bStopRequested.Load())
        {
            return false;
        }
        m_bStarted = true;
        if (Container::IsNull(request.Assets) || request.LogicalPath.empty())
        {
            Publish(VideoDecodePhase::Failed, VideoPlaybackError::AssetNotFound);
            return false;
        }
        if (Container::IsNull(request.Decoder))
        {
            Publish(VideoDecodePhase::Failed, VideoPlaybackError::DecoderUnavailable);
            return false;
        }

        m_Request = std::move(request);
        try
        {
            m_Thread.SetName("VideoDecode");
            m_Thread.Start([this]()
            {
                // 要求ごと移し、停止やエラーで抜けた場合もこのスレッドでデコーダを破棄する。
                Run(std::move(m_Request));
            });
        }
        catch (...)
        {
            request = std::move(m_Request);
            Publish(VideoDecodePhase::Failed, VideoPlaybackError::OutOfMemory);
            return false;
        }
        return true;
    }

    void VideoDecodeWorker::RequestStop()
    {
        {
            Thread::ScopedLock lock(m_StatusMutex);
            m_bStopRequested.Store(true);
        }
        // Initialize より先に呼んだ場合も、同じ待ち行列が停止要求を保持する。
        m_Queue.Stop();
    }

    void VideoDecodeWorker::Join()
    {
        m_Thread.Join();
    }

    VideoDecodeWorkerStatus VideoDecodeWorker::GetStatus() const
    {
        Thread::ScopedLock lock(m_StatusMutex);
        return m_Status;
    }

    void VideoDecodeWorker::Publish(VideoDecodePhase phase, VideoPlaybackError error)
    {
        Thread::ScopedLock lock(m_StatusMutex);
        // 停止による初期化の中断や空き待ちの解除を失敗として通知しない。
        if (!m_bStopRequested.Load())
        {
            m_Status = {phase, error};
        }
    }

    Container::TUniquePtr<Asset::CookedAudioData> VideoDecodeWorker::TakeAudio()
    {
        if (GetStatus().Phase != VideoDecodePhase::Ready)
        {
            return {};
        }
        return std::move(m_Audio);
    }

    void VideoDecodeWorker::Run(VideoDecodeRequest request)
    try
    {
        if (m_bStopRequested.Load())
        {
            return;
        }
        VideoStreamReader reader;
        const auto error = reader.Open(*request.Assets, request.LogicalPath, request.Variant);
        if (m_bStopRequested.Load())
        {
            return;
        }
        if (error != VideoPlaybackError::None)
        {
            Publish(VideoDecodePhase::Failed, error);
            return;
        }

        m_Format = reader.GetFormat();
        m_Duration = reader.GetDuration();
        m_AudioOffsetMicroseconds = reader.GetInfo().AudioOffsetMicroseconds;
        VideoFrameLayout layout;
        if (!TryMakeVideoFrameLayout(m_Format.Width, m_Format.Height, layout))
        {
            Publish(VideoDecodePhase::Failed, VideoPlaybackError::InvalidVideoFormat);
            return;
        }
        if (!m_Queue.Initialize(layout, request.QueueFrameCount))
        {
            Publish(VideoDecodePhase::Failed, VideoPlaybackError::OutOfMemory);
            return;
        }
        if (m_bStopRequested.Load())
        {
            return;
        }
        if (!request.Decoder->Open(m_Format))
        {
            Publish(VideoDecodePhase::Failed, VideoPlaybackError::DecoderUnavailable);
            return;
        }
        if (m_bStopRequested.Load())
        {
            return;
        }

        const auto& path = reader.GetInfo().AudioLogicalPath;
        if (!path.empty())
        {
            LoadAudio(*request.Assets, path);
        }
        const auto result = DecodeFrames(reader, *request.Decoder);
        if (result != VideoPlaybackError::None)
        {
            Publish(VideoDecodePhase::Failed, result);
        }
    }
    catch (...)
    {
        Publish(VideoDecodePhase::Failed, VideoPlaybackError::DecodeFailed);
    }

    void VideoDecodeWorker::LoadAudio(const Asset::AssetSystem& assets, const Container::AnsiString& path)
    {
        try
        {
            const auto resolved = assets.ResolveAsset(path, Asset::AssetKind::Audio);
            if (!m_bStopRequested.Load() && resolved.UsedCooked())
            {
                auto parsed = Asset::ParseCookedAudio(resolved.Blob);
                if (parsed.Succeeded())
                {
                    m_Audio = Container::MakeUnique<Asset::CookedAudioData>(std::move(parsed.Audio));
                    return;
                }
            }
        }
        catch (...)
        {
            // 音声の確保に失敗した場合も、読み込みや解析の失敗と同じ扱いにする。
        }
        if (!m_bStopRequested.Load())
        {
            NORVES_LOG_WARNING("Video", "動画の音声を読み込めないため、映像だけを再生します。path=%s", path.c_str());
        }
    }

    VideoPlaybackError VideoDecodeWorker::DecodeFrames(const VideoStreamReader& reader, IVideoDecoder& decoder)
    {
        const auto& frames = reader.GetInfo().Frames;
        Output output{frames};
        Container::VariableArray<uint8_t> packet;
        for (size_t i = 0; i < frames.size(); ++i)
        {
            if (m_bStopRequested.Load())
            {
                return VideoPlaybackError::None;
            }
            if (!reader.ReadFrame(i, packet))
            {
                return VideoPlaybackError::PackageReadFailed;
            }

            bool bRetriedWithoutOutput = false;
            while (!m_bStopRequested.Load())
            {
                const auto status = decoder.SubmitPacket(packet, frames[i].Pts);
                if (m_bStopRequested.Load())
                {
                    return VideoPlaybackError::None;
                }
                if (status != VideoDecodeStatus::Success && status != VideoDecodeStatus::NeedOutput)
                {
                    return VideoPlaybackError::DecodeFailed;
                }

                const size_t before = output.NextIndex;
                if (ReceiveFrames(decoder, output) != VideoDecodeStatus::NeedInput)
                {
                    return VideoPlaybackError::DecodeFailed;
                }
                if (status == VideoDecodeStatus::Success)
                {
                    break;
                }
                // パケットが未受理で 1 枚も出せない状態が再送後も続けば、以後も進めない。
                const bool bNoOutput = output.NextIndex == before;
                if (bNoOutput && bRetriedWithoutOutput)
                {
                    return VideoPlaybackError::DecodeFailed;
                }
                bRetriedWithoutOutput = bNoOutput;
            }
        }

        if (m_bStopRequested.Load())
        {
            return VideoPlaybackError::None;
        }
        decoder.SignalEndOfStream();
        if (ReceiveFrames(decoder, output) != VideoDecodeStatus::EndOfStream)
        {
            return VideoPlaybackError::DecodeFailed;
        }
        m_Queue.SignalEndOfStream();
        if (!output.bReady)
        {
            Publish(VideoDecodePhase::Ready);
        }
        return VideoPlaybackError::None;
    }

    VideoDecodeStatus VideoDecodeWorker::ReceiveFrames(IVideoDecoder& decoder, Output& output)
    {
        while (!m_bStopRequested.Load())
        {
            if (!output.Frame)
            {
                output.Frame = m_Queue.AcquireWriteFrame();
            }
            if (m_bStopRequested.Load() || !output.Frame)
            {
                return VideoDecodeStatus::Error;
            }

            uint64_t pts = 0;
            const auto status = decoder.ReceiveFrame(output.Frame.GetTarget(), pts);
            if (m_bStopRequested.Load())
            {
                return VideoDecodeStatus::Error;
            }
            if (status != VideoDecodeStatus::Success)
            {
                // NeedInput のときは、借りた領域を次の出力に使う。
                return status;
            }

            // 索引のコマ番号には飛びがある。前回より後の範囲だけを探し、逆行と重複も拒む。
            while (output.NextIndex < output.Index.size() && output.Index[output.NextIndex].Pts < pts)
            {
                ++output.NextIndex;
            }
            int64_t timeNs = 0;
            if (output.NextIndex == output.Index.size() || output.Index[output.NextIndex].Pts != pts ||
                !TryGetFrameTime(m_Format, pts, timeNs) || !m_Queue.Enqueue(std::move(output.Frame), pts, timeNs))
            {
                return VideoDecodeStatus::Error;
            }
            ++output.NextIndex;

            // 次の空きを待つ前に、GameThread がフレームを取り出せるようにする。
            if (!output.bReady && m_Queue.IsFull())
            {
                Publish(VideoDecodePhase::Ready);
                output.bReady = true;
            }
        }
        return VideoDecodeStatus::Error;
    }
} // namespace NorvesLib::Modules::Video::Private

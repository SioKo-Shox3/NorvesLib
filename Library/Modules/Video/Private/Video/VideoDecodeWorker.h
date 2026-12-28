#pragma once

#include "Video/VideoFrameQueue.h"
#include "Asset/AssetManifest.h"
#include "Asset/CookedAudioFormat.h"
#include "Container/String.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"
#include "Thread/Thread.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Modules::Video::Private
{
    class VideoStreamReader;

    struct VideoDecodeRequest
    {
        Core::Container::TSharedPtr<const Core::Asset::AssetSystem> Assets;
        Core::Container::AnsiString LogicalPath;
        Core::Container::AnsiString Variant = Core::Asset::AssetManifest::DefaultVariant;
        Core::Container::TUniquePtr<IVideoDecoder> Decoder;
        size_t QueueFrameCount = 5;
    };

    enum class VideoDecodePhase : uint8_t
    {
        Preparing,
        Ready,
        Failed,
    };

    struct VideoDecodeWorkerStatus
    {
        VideoDecodePhase Phase = VideoDecodePhase::Preparing;
        VideoPlaybackError Error = VideoPlaybackError::None;
    };

    /// 動画 1 本の読み込みと復号を専用スレッドで行う。
    class VideoDecodeWorker final
    {
    public:
        VideoDecodeWorker() = default;
        VideoDecodeWorker(const VideoDecodeWorker&) = delete;
        VideoDecodeWorker& operator=(const VideoDecodeWorker&) = delete;
        ~VideoDecodeWorker();

        /// GameThread で 1 回だけ開始する。成功した場合は要求の所有権を引き取る。
        [[nodiscard]] bool Start(VideoDecodeRequest&& request);
        /// どのスレッドからでも停止を要求できる。復号の終了は待たない。
        void RequestStop();
        /// GameThread で終了を待つ。途中で再生をやめる場合は先に RequestStop を呼ぶ。
        void Join();

        /// どのスレッドからも段階と失敗の理由をまとめて読める。Ready の後も Failed になり得る。
        [[nodiscard]] VideoDecodeWorkerStatus GetStatus() const;

        // 以下は GameThread が GetStatus で Ready を確認してから使う。長さの単位はナノ秒。
        [[nodiscard]] const VideoStreamFormat& GetFormat() const noexcept { return m_Format; }
        [[nodiscard]] int64_t GetDuration() const noexcept { return m_Duration; }
        [[nodiscard]] int64_t GetAudioOffsetMicroseconds() const noexcept { return m_AudioOffsetMicroseconds; }
        [[nodiscard]] VideoFrameQueue& GetQueue() noexcept { return m_Queue; }
        /// 音声がない場合と、すでに取り出した場合は空を返す。
        [[nodiscard]] Core::Container::TUniquePtr<Core::Asset::CookedAudioData> TakeAudio();

    private:
        struct Output;

        void Publish(VideoDecodePhase phase, VideoPlaybackError error = VideoPlaybackError::None);
        void Run(VideoDecodeRequest request);
        void LoadAudio(const Core::Asset::AssetSystem& assets, const Core::Container::AnsiString& path);
        [[nodiscard]] VideoPlaybackError DecodeFrames(const VideoStreamReader& reader, IVideoDecoder& decoder);
        [[nodiscard]] VideoDecodeStatus ReceiveFrames(IVideoDecoder& decoder, Output& output);

        Thread::Thread m_Thread;
        VideoDecodeRequest m_Request;
        bool m_bStarted = false;
        Thread::Atomic<bool> m_bStopRequested{false};
        mutable Thread::Mutex m_StatusMutex;
        VideoDecodeWorkerStatus m_Status;

        VideoFrameQueue m_Queue;
        VideoStreamFormat m_Format;
        int64_t m_Duration = 0;
        int64_t m_AudioOffsetMicroseconds = 0;
        Core::Container::TUniquePtr<Core::Asset::CookedAudioData> m_Audio;
    };
} // namespace NorvesLib::Modules::Video::Private

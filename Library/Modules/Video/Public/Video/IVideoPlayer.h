#pragma once

#include "Video/VideoFrame.h"
#include "Asset/AssetManifest.h"
#include "Audio/AudioTypes.h"
#include "Container/String.h"

namespace NorvesLib::Modules::Video
{
    struct VideoPlaybackDesc
    {
        Core::Container::AnsiString LogicalPath;
        Core::Container::AnsiString Variant = Core::Asset::AssetManifest::DefaultVariant;
        size_t QueueFrameCount = 5; ///< 4～6 枚に収める。
        int64_t OutputLatencyMicroseconds = 0; ///< 正の値を指定すると映像の表示を遅らせる。
        float Volume = 1.0f;
        Audio::AudioBusId OutputBus = Audio::AudioBusId::Music;
    };

    struct VideoPresentation
    {
        bool bVisible = false;
        float Opacity = 1.0f;
    };

    struct VideoPlaybackStatus
    {
        VideoPlaybackState State = VideoPlaybackState::Idle;
        VideoPlaybackError Error = VideoPlaybackError::None;
        VideoStreamFormat Format;
        int64_t PositionNs = 0; ///< 出力遅延を補正する前の再生時刻。
        int64_t DurationNs = 0; ///< 最後のフレームの表示が終わる時刻。
        MasterClockKind ClockKind = MasterClockKind::Frame;
    };

    /// GameThread 専用。操作を受け付けない状態では何も変えずに false を返す。
    class IVideoPlayer
    {
    public:
        virtual ~IVideoPlayer() = default;

        /// 今の動画を閉じて準備を始める。開始後の失敗は GetStatus で確認する。
        virtual bool Open(const VideoPlaybackDesc& desc) = 0;
        /// 準備中なら、準備が整い次第再生する。
        virtual bool Play() = 0;
        virtual bool Pause() = 0;
        virtual bool Resume() = 0;
        /// 準備中でも打ち切れる。復号スレッドの終了は次の更新で待つ。
        virtual bool Skip() = 0;
        /// 復号スレッドの終了を待ち、表示中のフレームを手放す。
        virtual bool Close() = 0;

        /// 表示の指定は Close で初期値に戻る。再生が終了しても指定は保たれる。
        virtual void SetPresentation(const VideoPresentation& presentation) = 0;
        [[nodiscard]] virtual VideoPresentation GetPresentation() const = 0;

        [[nodiscard]] virtual VideoPlaybackStatus GetStatus() const = 0;
        /// 準備が整えば、再生前や一時停止中でも、まだ表示中のコマがなければ最初のコマを返す。
        /// 画面に表示するかどうかは SetPresentation で指定する。
        /// 再生終了、スキップ、失敗の後も Close または次の Open まで最後の表示を保つ。
        [[nodiscard]] virtual Core::Container::TSharedPtr<const VideoFrame> GetDisplayedFrame() const = 0;
    };
} // namespace NorvesLib::Modules::Video

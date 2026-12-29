#pragma once

#include "Video/VideoTypes.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"

namespace NorvesLib::Modules::Video
{
    enum class VideoDecodeStatus : uint8_t
    {
        Success,     // パケットを受け取った、または 1 枚を書き込んだ。
        NeedOutput,  // 出力を取り出すまで次のパケットを受け取れない。
        NeedInput,   // まだ出力できないので追加入力が必要。
        EndOfStream, // 入力が終了し、残りのフレームもすべて出力した。
        Error,       // 入出力が不正、または復号に失敗した。
    };

    /// 呼び出し側が用意する YUV420 の書き込み先。各標本は 16 ビットの下位 10 ビットに格納する（0～1023）。
    /// Layout には TryMakeVideoFrameLayout の結果を使い、各面には互いに重ならない領域を渡す。
    struct VideoFrameTarget
    {
        Core::Container::Span<uint16_t> Y;
        Core::Container::Span<uint16_t> U;
        Core::Container::Span<uint16_t> V;
        VideoFrameLayout Layout;
    };

    /// 生成後に復号スレッドへ渡してよい。Open から破棄までは同じ 1 本のスレッドだけで扱う。
    class IVideoDecoder
    {
    public:
        virtual ~IVideoDecoder() = default;

        /// 復号を始める前に 1 回だけ呼ぶ。対応しない形式なら false を返す。
        [[nodiscard]] virtual bool Open(const VideoStreamFormat& format) = 0;

        /// 1 フレーム分のデータと表示順のコマ番号を渡す。データは呼び出し中だけ有効。
        /// NeedOutput では未受理なので、ReceiveFrame で取り出した後に同じパケットを再送する。
        [[nodiscard]] virtual VideoDecodeStatus SubmitPacket(Core::Container::Span<const uint8_t> packet, uint64_t pts) = 0;

        /// 入力を終える。残りを取り出すと ReceiveFrame は EndOfStream を返す。
        virtual void SignalEndOfStream() = 0;

        /// 表示順に 1 枚を書き込む。まだ出せなければ NeedInput、出力先と寸法が違えば Error を返す。
        /// Success 以外では outPts を変えず、出力先の内容は保証しない。
        [[nodiscard]] virtual VideoDecodeStatus ReceiveFrame(const VideoFrameTarget& target, uint64_t& outPts) = 0;
    };

    struct VideoDecoderOptions
    {
        /// 0 の場合、デコーダの実装が復号スレッド数を論理コア数の半分（少なくとも 1）に決める。
        uint32_t ThreadCount = 0;
    };

    using VideoDecoderFactory = Core::Container::TUniquePtr<IVideoDecoder> (*)(const VideoDecoderOptions&);
} // namespace NorvesLib::Modules::Video

#pragma once

#include "Audio/AudioDecoder.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::Audio::Private
{
    /// チャンクの作成条件。フレーム番号は音声の先頭を 0 とする。
    struct AudioStreamFeederDesc
    {
        uint64_t TotalFrames = 0;
        uint16_t ChannelCount = 0;
        /// 最初に復号するフレーム。休眠から復帰するときは再開位置を指定する。
        uint64_t StartFrame = 0;
        bool bLoop = false;
        uint64_t LoopBeginFrame = 0;
        /// ループ区間に含まれない最初のフレーム。
        uint64_t LoopEndFrame = 0;
        /// 1 チャンクに格納する最大フレーム数。
        uint32_t ChunkFrames = 0;
    };

    /// PCM16 のチャンク。Bytes は次の ProduceChunk、Reset、再初期化または破棄まで有効。
    struct AudioStreamChunk
    {
        Core::Container::Span<const uint8_t> Bytes;
        uint32_t FrameCount = 0;
        /// このチャンクでストリームが終わる。
        bool bEndOfStream = false;
        /// 復号またはシークに失敗して打ち切った。
        bool bDecodeFailed = false;
    };

    /// ボイス専用のデコーダから PCM16 チャンクを組み立てる。
    /// ループ区間とチャンクの境界が一致しなくても、区間を切れ目なく繰り返した系列を返す。
    class AudioStreamFeeder
    {
    public:
        /// デコーダを受け取り、開始位置へシークしてチャンクの領域を確保する。
        [[nodiscard]] bool Initialize(Core::Container::TUniquePtr<IAudioDecoder> decoder, const AudioStreamFeederDesc& desc);
        /// 次のチャンクを返す。終了後は空のチャンクを返す。
        [[nodiscard]] AudioStreamChunk ProduceChunk();
        /// 終端のチャンクを返した後、または未初期化なら true を返す。
        [[nodiscard]] bool IsFinished() const noexcept;
        /// 次に復号するフレーム番号を返す。
        [[nodiscard]] uint64_t GetNextSourceFrame() const noexcept;
        /// デコーダとチャンクの領域を手放す。
        void Reset() noexcept;

    private:
        Core::Container::TUniquePtr<IAudioDecoder> m_Decoder;
        Core::Container::VariableArray<int16_t> m_Samples;
        AudioStreamFeederDesc m_Desc;
        uint64_t m_Position = 0;
        bool m_bFinished = false;
    };
}

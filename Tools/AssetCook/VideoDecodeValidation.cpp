#include "VideoDecodeValidation.h"
#include "Video/Dav1dVideoDecoder.h"

#include <cstdio>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        uint64_t HashPlane(Core::Container::Span<const uint16_t> samples)
        {
            return Core::Asset::ComputeAssetPackagePayloadHash(
                reinterpret_cast<const uint8_t*>(samples.data()), samples.size_bytes());
        }
    }

    bool ValidateVideoDecode(const Core::Asset::CookedVideoData& video,
                             Core::Container::VariableArray<VideoFrameHash>& outHashes,
                             Core::Container::AnsiString& outError)
    {
        using namespace Modules::Video;
        const auto format = MakeVideoStreamFormat(video.Info);
        const auto fail = [&](size_t frame, const char* reason)
        {
            char number[32];
            std::snprintf(number, sizeof(number), "%zu", frame);
            outError = "コマ番号 ";
            outError += number;
            outError += "（0 始まり）で";
            outError += reason;
            outError += "IVF のヘッダと同じ寸法の AV1（10bit・4:2:0）を指定してください。";
            return false;
        };

        auto decoder = CreateDav1dVideoDecoder({});
        VideoFrameLayout layout;
        if (!TryMakeVideoFrameLayout(format.Width, format.Height, layout) || !decoder || !decoder->Open(format))
        {
            return fail(0, "復号を開始できませんでした。");
        }

        // 各面は行末に余白がない。次のフレームで上書きする前に面全体を一度に読み取る。
        Core::Container::VariableArray<uint16_t> samples(layout.TotalSamples);
        const size_t ySize = static_cast<size_t>(layout.Y.Width) * layout.Y.Height;
        const size_t uvSize = static_cast<size_t>(layout.U.Width) * layout.U.Height;
        const VideoFrameTarget target{
            {samples.data(), ySize},
            {samples.data() + ySize, uvSize},
            {samples.data() + ySize + uvSize, uvSize},
            layout
        };

        Core::Container::VariableArray<VideoFrameHash> hashes;
        hashes.reserve(format.FrameCount);
        size_t input = 0;
        bool stalled = false;
        while (true)
        {
            const bool draining = input == format.FrameCount;
            bool accepted = false;
            if (draining)
            {
                decoder->SignalEndOfStream();
            }
            else
            {
                const auto status = decoder->SubmitPacket(video.GetFrameBytes(input), video.Info.Frames[input].Pts);
                accepted = status == VideoDecodeStatus::Success;
                if (!accepted && status != VideoDecodeStatus::NeedOutput)
                {
                    return fail(input, "AV1 のデータを受け取れませんでした。");
                }
            }

            const size_t before = hashes.size();
            while (true)
            {
                uint64_t pts = 0;
                const auto status = decoder->ReceiveFrame(target, pts);
                if (draining && status == VideoDecodeStatus::EndOfStream)
                {
                    if (hashes.size() != format.FrameCount)
                    {
                        return fail(hashes.size(), "映像が途切れ、フレーム数が足りません。");
                    }
                    outHashes = std::move(hashes);
                    return true;
                }
                if (!draining && status == VideoDecodeStatus::NeedInput)
                {
                    break;
                }
                if (status != VideoDecodeStatus::Success)
                {
                    return fail(hashes.size(), "映像を復号できませんでした。");
                }
                if (hashes.size() >= format.FrameCount)
                {
                    return fail(hashes.size(), "索引の枚数を超えるフレームが出力されました。");
                }
                if (pts != video.Info.Frames[hashes.size()].Pts)
                {
                    return fail(hashes.size(), "復号した映像の表示時刻が索引と一致しません。");
                }
                hashes.push_back({HashPlane(target.Y), HashPlane(target.U), HashPlane(target.V)});
            }

            // 未受理で出力もなければ、同じ入力を一度だけ再送する。
            const bool noProgress = !accepted && hashes.size() == before;
            if (stalled && noProgress)
            {
                return fail(input, "再送しても復号が進みませんでした。");
            }
            stalled = noProgress;
            if (accepted)
            {
                ++input;
            }
        }
    }
} // namespace NorvesLib::Tools::AssetCook

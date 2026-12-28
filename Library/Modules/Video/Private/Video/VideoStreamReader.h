#pragma once

#include "Video/VideoTypes.h"
#include "Asset/AssetManifest.h"
#include "Container/PointerTypes.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
    class PackageEntrySource;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Modules::Video::Private
{
    /// 復号スレッドで NVVID v0 の索引を保持し、指定されたフレームだけを読み込む。
    /// マニフェストとパッケージ索引のハッシュは照合するが、範囲読みでは
    /// ペイロード全体のハッシュを検証できない。
    class VideoStreamReader final
    {
    public:
        /// 開き直すときは、失敗した場合も前の動画を閉じる。
        [[nodiscard]] VideoPlaybackError Open(const Core::Asset::AssetSystem& assets,
                                              Core::Container::AnsiStringView logicalPath,
                                              Core::Container::AnsiStringView variant = Core::Asset::AssetManifest::DefaultVariant);

        /// 先頭を 0 とする番号で、符号化された 1 フレームを読み込む。
        [[nodiscard]] bool ReadFrame(size_t frame, Core::Container::VariableArray<uint8_t>& buffer) const;

        [[nodiscard]] const Core::Asset::CookedVideoInfo& GetInfo() const noexcept { return m_Info; }
        [[nodiscard]] const VideoStreamFormat& GetFormat() const noexcept { return m_Format; }
        /// 最後のフレームの表示が終わる時刻をナノ秒で返す。
        [[nodiscard]] int64_t GetDuration() const noexcept { return m_Duration; }

    private:
        Core::Container::TSharedPtr<const Core::Asset::PackageEntrySource> m_Entry;
        Core::Asset::CookedVideoInfo m_Info;
        VideoStreamFormat m_Format;
        int64_t m_Duration = 0;
    };
} // namespace NorvesLib::Modules::Video::Private

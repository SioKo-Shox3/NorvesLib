#pragma once

#include "Video/IVideoDecoder.h"
#include "Video/IVideoPlayer.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::Video
{
    inline constexpr const char* kVideoModuleName = "NorvesVideoModule";

    struct VideoModuleOptions
    {
        /// 動画ごとにデコーダを作る。未指定なら Open は DecoderUnavailable で失敗する。
        VideoDecoderFactory CreateDecoder = nullptr;
        VideoDecoderOptions Decoder;
    };

    /// 音声を使う場合は Audio を Video より先に登録する。
    /// 終了処理は登録の逆順に進むため、音声サービスの終了前に動画のボイスを破棄できる。
    class IVideoModule : public Core::Module::IModule
    {
    public:
        [[nodiscard]] virtual IVideoPlayer& GetPlayer() = 0;
    };

    [[nodiscard]] Core::Container::TUniquePtr<IVideoModule> CreateVideoModule(const VideoModuleOptions& options = {});
    IVideoModule* RegisterVideoModule(Core::Module::ModuleRegistry& registry, const VideoModuleOptions& options = {});

    inline IVideoModule* FindVideoModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<IVideoModule*>(registry.FindModule(Core::Identity(kVideoModuleName)));
    }
} // namespace NorvesLib::Modules::Video

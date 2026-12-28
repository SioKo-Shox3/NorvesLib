#include "Video/IVideoModule.h"

#include "Video/FakeVideoDecoder.h"
#include "Video/VideoOverlayPass.h"
#include "Video/VideoPlayer.h"
#include "Module/IRenderModule.h"
#include "Engine/Engine.h"
#include "Engine/SimulationPauseState.h"
#include "Logging/LogMacros.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/RenderingCoordinator.h"

namespace NorvesLib::Modules::Video
{
    namespace
    {
        VideoDecoderFactory SelectDecoderFactory(const VideoModuleOptions& options)
        {
            if (options.CreateDecoder)
            {
                return options.CreateDecoder;
            }
#if NORVES_BUILD_DEVELOPMENT
            NORVES_LOG_WARNING("Video", "VIDEO_MODULE decoder=fake 映像は復号せず、確認用の模様を表示します");
            return &CreateFakeVideoDecoder;
#else
            return nullptr;
#endif
        }

        class VideoModule final : public IVideoModule, public Core::Module::IRenderModule
        {
        public:
            VideoModule(Core::Module::ModuleRegistry& registry, const VideoModuleOptions& options)
                : m_Player(registry, SelectDecoderFactory(options))
            {
            }

            Core::Identity GetModuleId() const override { return Core::Identity(kVideoModuleName); }
            const char* GetName() const override { return kVideoModuleName; }
            IVideoPlayer& GetPlayer() override { return m_Player; }

            bool Install(Core::Engine::Engine& engine) override
            {
                m_Engine = &engine;
                return true;
            }

            bool Initialize() override
            {
                m_Player.SetEngine(m_Engine);
                if (auto device = m_Engine->GetRenderWorld().GetRenderingCoordinator().GetDevice())
                {
                    m_OverlayPass.SetDevice(device);
                }
                OnPauseStateChanged(m_Engine->GetSimulationPauseState().GetActiveReasons());
                return true;
            }

            void Tick(float deltaTime) override
            {
                m_Player.Tick(deltaTime);
            }

            void OnPauseStateChanged(uint32_t reasons) override
            {
                using Core::Engine::EPauseReason;
                constexpr uint32_t suspendReasons = PauseReasonBit(EPauseReason::FocusLost) |
                                                    PauseReasonBit(EPauseReason::Minimized);
                m_Player.SetSuspended((reasons & suspendReasons) != 0);
            }

            Core::Rendering::IViewPass* GetOverlayPass() override
            {
                const VideoPresentation presentation = m_Player.GetPresentation();
                if (!presentation.bVisible)
                {
                    m_OverlayPass.Hide();
                    // 描かずに捨てたパケットの参照も、各スロットに空の内容を上書きして手放す。
                    return m_OverlayPass.HasStagedSlots() ? &m_OverlayPass : nullptr;
                }
                m_OverlayPass.SetPending(m_Player.GetDisplayedFrame(), presentation.Opacity);
                return &m_OverlayPass;
            }

            void Shutdown() override
            {
                m_OverlayPass.Shutdown();
                m_Player.Shutdown();
                m_Engine = nullptr;
            }

        private:
            Private::VideoPlayer m_Player;
            Private::VideoOverlayPass m_OverlayPass;
            Core::Engine::Engine* m_Engine = nullptr;
        };
    } // 無名名前空間

    Core::Container::TUniquePtr<IVideoModule> CreateVideoModule(const VideoModuleOptions& options)
    {
        return Core::Container::MakeUnique<VideoModule>(Core::Module::GetModuleRegistry(), options);
    }

    IVideoModule* RegisterVideoModule(Core::Module::ModuleRegistry& registry, const VideoModuleOptions& options)
    {
        if (auto* existing = FindVideoModule(registry))
        {
            return existing;
        }
        return dynamic_cast<IVideoModule*>(registry.Register(Core::Container::MakeUnique<VideoModule>(registry, options)));
    }
} // namespace NorvesLib::Modules::Video

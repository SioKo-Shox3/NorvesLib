#include "Video/IVideoModule.h"

#include "Video/Dav1dVideoDecoder.h"
#include "Video/VideoPlayer.h"
#include "Engine/Engine.h"
#include "Engine/SimulationPauseState.h"

namespace NorvesLib::Modules::Video
{
    namespace
    {
        class VideoModule final : public IVideoModule
        {
        public:
            VideoModule(Core::Module::ModuleRegistry& registry, const VideoModuleOptions& options)
                : m_Player(registry, options.CreateDecoder ? options.CreateDecoder : CreateDav1dVideoDecoder, options.Decoder)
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

            void Shutdown() override
            {
                m_Player.Shutdown();
                m_Engine = nullptr;
            }

        private:
            Private::VideoPlayer m_Player;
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

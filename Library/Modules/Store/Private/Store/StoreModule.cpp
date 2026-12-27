// ストアサービスとオーバーレイのポーズをモジュールの寿命に合わせて管理する。
#include "Store/IStoreModule.h"

#include "Store/StoreOverlayPauseLink.h"
#include "Asset/AssetFileReader.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"

#include <utility>

namespace NorvesLib::Modules::Store
{
    namespace
    {
        constexpr const char* kStoreModuleName = "NorvesStoreModule";

        StoreAchievementTable LoadAchievementTable(const Core::Container::AnsiString& path)
        {
            try
            {
                Core::Asset::AssetFileReader reader;
                Core::Asset::AssetReadRequest request;
                request.InputPath = path;
                request.bAllowAbsolutePath = false;
                request.MaxReadBytes = 1024 * 1024;
                const auto asset = reader.Read(request);
                if (!asset.Succeeded())
                {
                    NORVES_LOG_WARNING("Store", "STORE_MODULE achievements=0 reason=read_failed path=\"%s\" "
                                       "実績の対応表を読めないため、空の表で続けます。", path.c_str());
                    return {};
                }

                Core::Container::String text;
                if (!asset.Blob.IsEmpty())
                {
                    const auto* data = asset.Blob.GetData();
                    const size_t size = asset.Blob.GetSize();
                    const size_t offset = size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF ? 3 : 0;
                    text.append(reinterpret_cast<const char*>(data + offset), size - offset);
                }

                StoreAchievementTable table;
                Core::Container::String error;
                if (!table.LoadFromJson(text, error))
                {
                    NORVES_LOG_WARNING("Store", "STORE_MODULE achievements=0 reason=rejected path=\"%s\" "
                                       "detail=\"%s\" 空の表で続けます。", path.c_str(), error.c_str());
                    return {};
                }
                return table;
            }
            catch (...)
            {
                NORVES_LOG_WARNING("Store", "STORE_MODULE achievements=0 reason=exception path=\"%s\" "
                                   "実績の対応表の読み込み中に例外が発生したため、空の表で続けます。", path.c_str());
                return {};
            }
        }

        class StoreModule final : public IStoreModule
        {
        public:
            explicit StoreModule(const StoreModuleOptions& options)
                : m_Options(options), m_Fallback(CreateNullStoreService())
            {
            }

            Core::Identity GetModuleId() const override
            {
                return Core::Identity(kStoreModuleName);
            }

            const char* GetName() const override
            {
                return kStoreModuleName;
            }

            bool Install(Core::Engine::Engine& engine) override
            {
                m_Engine = &engine;
                return true;
            }

            /**
             * @brief 実績の対応表を読み、ストアサービスを初期化する。
             * @details 起動を止めるかどうかは起動前の確認で決める。ここで false を返すと全モジュールが
             *          巻き戻されるため、サービスの初期化に失敗しても true を返す。以後の実績や統計の操作は
             *          InvalidState を返す。
             */
            bool Initialize() override
            {
                if (!m_Engine)
                {
                    return false;
                }
                if (m_Service)
                {
                    return true;
                }

                auto table = LoadAchievementTable(m_Options.AchievementTablePath);
                [[maybe_unused]] const size_t achievementCount = table.GetCount();
                m_Service = CreateNullStoreService(std::move(table));
                const StoreResult result = m_Service->Initialize();
                if (result != StoreResult::Success)
                {
                    NORVES_LOG_ERROR("Store", "STORE_MODULE init=failed backend=%s reason=%s "
                                     "ストアサービスを初期化できませんでした。", m_Service->GetBackendName(), ToString(result));
                    return true;
                }

                if (m_Options.bPauseWorldWhileOverlayActive)
                {
                    m_OverlayPause.Bind(GetStoreService(), m_Engine->GetSimulationPauseState());
                }
                NORVES_LOG_INFO("Store", "STORE_MODULE init=ok backend=%s achievements=%zu pause_on_overlay=%d",
                                m_Service->GetBackendName(), achievementCount, m_Options.bPauseWorldWhileOverlayActive ? 1 : 0);
                return true;
            }

            void Tick(float deltaSeconds) override
            {
                if (m_Service)
                {
                    m_Service->Tick(deltaSeconds);
                }
            }

            void Shutdown() override
            {
                if (!m_Service || m_bShuttingDown)
                {
                    return;
                }
                // オーバーレイを閉じる通知の処理中にサービスが破棄されるのを防ぐ。
                m_bShuttingDown = true;
                m_Service->Shutdown();
                m_OverlayPause.Unbind();
                m_Service.reset();
                m_bShuttingDown = false;
            }

            void Uninstall(Core::Engine::Engine& engine) override
            {
                if (m_Engine == &engine)
                {
                    m_Engine = nullptr;
                }
            }

            IStoreService& GetStoreService() override
            {
                return m_Service ? *m_Service : *m_Fallback;
            }

        private:
            StoreModuleOptions m_Options;
            Core::Engine::Engine* m_Engine = nullptr;
            Core::Container::TUniquePtr<IStoreService> m_Fallback;
            Core::Container::TUniquePtr<IStoreService> m_Service;
            StoreOverlayPauseLink m_OverlayPause;
            bool m_bShuttingDown = false;
        };
    }

    Core::Container::TUniquePtr<IStoreModule> CreateStoreModule(const StoreModuleOptions& options)
    {
        return Core::Container::MakeUnique<StoreModule>(options);
    }

    IStoreModule* RegisterStoreModule(Core::Module::ModuleRegistry& registry, const StoreModuleOptions& options)
    {
        if (IStoreModule* existing = FindStoreModule(registry))
        {
            return existing;
        }
        return dynamic_cast<IStoreModule*>(registry.Register(CreateStoreModule(options)));
    }

    IStoreModule* FindStoreModule(Core::Module::ModuleRegistry& registry)
    {
        return dynamic_cast<IStoreModule*>(registry.FindModule(Core::Identity(kStoreModuleName)));
    }
}

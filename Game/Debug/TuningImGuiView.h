#if defined(NORVES_ENABLE_IMGUI)

#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "ImGuiModule/IImGuiView.h"

namespace NorvesLib::Debug
{
    class TuningRegistry;
}

namespace Game::Debug
{
    /// 登録簿の調整値をグループごとに編集する画面。
    class TuningImGuiView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
        void SetRegistry(NorvesLib::Debug::TuningRegistry* pRegistry) { m_pRegistry = pRegistry; }

        void OnImGui() override;

        const char* GetViewName() const override
        {
            return "Tuning";
        }

    private:
        // エンジンが所有する登録簿を借りる。グループや項目は描画のたびに取得する。
        NorvesLib::Debug::TuningRegistry* m_pRegistry = nullptr;
    };
} // 名前空間 Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI

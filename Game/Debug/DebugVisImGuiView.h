#if defined(NORVES_ENABLE_IMGUI)

#pragma once

// ---------------------------------------------------------------------------
// 「デバッグ表示」の ImGui の窓
//
// 可視化の切り替え（Debug::VisFlag の表の行ごと）、シミュレーションのポーズと 1 歩、デバッグのフリーカメラの切り替えを並べる。
// 入力のアクション（Debug の文脈の F6・F7・F8。ほかの文脈が上の場面では DebugToolInput が同じキーを受け取る）と同じ操作を、この窓からもできる。
// 開発ビルドだけ。
// ---------------------------------------------------------------------------

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "ImGuiModule/IImGuiView.h"

namespace Game::Debug
{
    class DebugCameraOverride;

    /// デバッグ表示の窓（可視化の切り替え・コマ送り・フリーカメラ）
    class DebugVisImGuiView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
        /// フリーカメラの切り替え先（非所有。nullptr なら項目を出さない）
        void SetCameraOverride(DebugCameraOverride* pCameraOverride) { m_pCameraOverride = pCameraOverride; }

        void OnImGui() override;

        const char* GetViewName() const override
        {
            return "DebugVisImGuiView";
        }

    private:
        // handler が所有するフリーカメラの借用ポインタ。delete しない
        DebugCameraOverride* m_pCameraOverride = nullptr;
    };

} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

#endif // NORVES_ENABLE_IMGUI

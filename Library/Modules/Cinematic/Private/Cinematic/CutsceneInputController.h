// カットシーン再生中の入力をオーバーレイ優先度で受け、InputMapper へ直接渡す。
#pragma once

#include "Input/IInputController.h"

namespace NorvesLib::Core::Input
{
    class InputMapper;
    class InputRouter;
}

namespace NorvesLib::Modules::Cinematic
{
    /// カットシーン再生中に入力を InputMapper へ渡し、下位への通常入力の配送を止める。GameThread 専用。
    /// InputMapper はこのコントローラより長く、InputRouter は登録中に生存していること。
    /// 登録・解除・破棄は入力配送の外で行う。
    class CutsceneInputController final : public Core::Input::IInputController
    {
    public:
        explicit CutsceneInputController(Core::Input::InputMapper& mapper);
        ~CutsceneInputController() override;

        CutsceneInputController(const CutsceneInputController&) = delete;
        CutsceneInputController& operator=(const CutsceneInputController&) = delete;
        CutsceneInputController(CutsceneInputController&&) = delete;
        CutsceneInputController& operator=(CutsceneInputController&&) = delete;

        /// オーバーレイ優先度で登録する。登録済みなら現在の登録を維持し、true を返す。
        bool Attach(Core::Input::InputRouter& router);
        /// 登録していれば解除する。
        void Detach();
        [[nodiscard]] bool IsAttached() const;

        bool OnKey(const Core::Input::KeyEvent& event) override;
        bool OnMouseButton(const Core::Input::MouseButtonEvent& event) override;
        bool OnMouseRawMove(const Core::Input::MouseRawMoveEvent& event) override;
        bool OnMouseScroll(const Core::Input::MouseScrollEvent& event) override;
        bool OnMouseMove(const Core::Input::MouseMoveEvent&) override;
        bool OnChar(const Core::Input::CharEvent&) override;
        bool OnGamepadButton(const Core::Input::GamepadButtonEvent& event) override;
        bool OnGamepadSample(const Core::Input::GamepadSampleEvent& event) override;
        const char* DebugName() const override { return "CutsceneInputController"; }

    private:
        Core::Input::InputMapper& m_Mapper;
        Core::Input::InputRouter* m_Router = nullptr;
    };
}

// カットシーン再生中の通常入力を消費し、InputMapper が扱うイベントを転送する。
#include "Cinematic/CutsceneInputController.h"
#include "Input/InputMapper.h"
#include "Input/InputRouter.h"

namespace NorvesLib::Modules::Cinematic
{
    CutsceneInputController::CutsceneInputController(Core::Input::InputMapper& mapper)
        : m_Mapper(mapper)
    {
    }

    CutsceneInputController::~CutsceneInputController()
    {
        Detach();
    }

    bool CutsceneInputController::Attach(Core::Input::InputRouter& router)
    {
        if (!IsAttached())
        {
            router.RegisterController(this, Core::Input::InputRouter::PriorityOverlay);
            m_Router = &router;
        }
        return true;
    }

    void CutsceneInputController::Detach()
    {
        if (m_Router)
        {
            m_Router->UnregisterController(this);
            m_Router = nullptr;
        }
    }

    bool CutsceneInputController::IsAttached() const
    {
        return m_Router != nullptr;
    }

    bool CutsceneInputController::OnKey(const Core::Input::KeyEvent& event)
    {
        m_Mapper.OnKey(event);
        return true;
    }

    bool CutsceneInputController::OnMouseButton(const Core::Input::MouseButtonEvent& event)
    {
        m_Mapper.OnMouseButton(event);
        return true;
    }

    bool CutsceneInputController::OnMouseRawMove(const Core::Input::MouseRawMoveEvent& event)
    {
        m_Mapper.OnMouseRawMove(event);
        return true;
    }

    bool CutsceneInputController::OnMouseScroll(const Core::Input::MouseScrollEvent& event)
    {
        m_Mapper.OnMouseScroll(event);
        return true;
    }

    bool CutsceneInputController::OnMouseMove(const Core::Input::MouseMoveEvent&)
    {
        return true;
    }

    bool CutsceneInputController::OnChar(const Core::Input::CharEvent&)
    {
        return true;
    }

    bool CutsceneInputController::OnGamepadButton(const Core::Input::GamepadButtonEvent& event)
    {
        m_Mapper.OnGamepadButton(event);
        return true;
    }

    bool CutsceneInputController::OnGamepadSample(const Core::Input::GamepadSampleEvent& event)
    {
        m_Mapper.OnGamepadSample(event);
        return true;
    }
}

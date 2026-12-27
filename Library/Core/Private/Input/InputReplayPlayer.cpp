// .nvinput の入力をファイル順に注入し、再生の開始と終了でライブ入力を切り替える。
#include "Input/InputReplayPlayer.h"
#include "Input/InputSystem.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Input
{
    namespace
    {
        void InjectEvent(InputSystem& input, const InputReplayEvent& event)
        {
            switch (event.Kind)
            {
            case EInputReplayEventKind::Key:
                input.InjectKeyEvent(event.Key, event.Action);
                break;
            case EInputReplayEventKind::MouseButton:
                input.InjectMouseButton(event.Button, event.Action, event.X, event.Y);
                break;
            case EInputReplayEventKind::MouseMove:
                input.InjectMouseMove(event.X, event.Y, event.bAccumulateDelta);
                break;
            case EInputReplayEventKind::MouseScroll:
                input.InjectMouseScrollAxes(event.X, event.Y);
                break;
            case EInputReplayEventKind::RawMouseDelta:
                input.InjectRawMouseDelta(event.X, event.Y);
                break;
            case EInputReplayEventKind::Gamepad:
                input.InjectGamepadState(event.Slot, event.Gamepad, event.GamepadMode);
                break;
            case EInputReplayEventKind::Char:
                input.InjectCharEvent(event.Codepoint);
                break;
            case EInputReplayEventKind::ReleaseAll:
                input.ReleaseAll();
                break;
            case EInputReplayEventKind::MouseReset:
                input.ResetAbsoluteMouseTracking();
                break;
            }
        }

        void ReleaseReplayInput(InputSystem& input)
        {
            InputSystem::ScopedReplayInjection scope(input);
            input.ReleaseAll();
        }
    } // namespace

    bool InputReplayPlayer::Load(const Container::String& path, Container::String& outError)
    {
        if (m_bActive)
        {
            outError = "入力の再生中は別の記録を読み込めません";
            return false;
        }
        m_Data = {};
        m_PlayedFrames = 0;
        m_bLoaded = LoadInputReplayFile(path, m_Data, outError);
        return m_bLoaded;
    }

    void InputReplayPlayer::Start(InputSystem& input)
    {
        if (!m_bLoaded || m_bActive)
        {
            return;
        }
        m_NextEvent = 0;
        m_PlayedFrames = 0;
        m_bActive = true;
        input.ResetAbsoluteMouseTracking();
        input.SetLiveInputBlocked(true);
        // 先頭の 0 release_all は直後の InjectFrame で処理するため、ここで二重に取り消さない。
        const bool bStartsWithReleaseAll = !m_Data.Events.empty() && m_Data.Events.front().Frame == 0 &&
                                           m_Data.Events.front().Kind == EInputReplayEventKind::ReleaseAll;
        if (!bStartsWithReleaseAll)
        {
            ReleaseReplayInput(input);
        }
        LOG_INFO("INPUT_REPLAY_START frames=%u events=%u", m_Data.FrameCount, static_cast<uint32_t>(m_Data.Events.size()));
    }

    bool InputReplayPlayer::InjectFrame(InputSystem& input, uint32_t frame)
    {
        if (!m_bActive)
        {
            return false;
        }
        if (input.ConsumeLiveEscapePressed())
        {
            Stop(input, "escape");
            return false;
        }
        if (frame >= m_Data.FrameCount)
        {
            Stop(input, "end");
            return false;
        }

        InputSystem::ScopedReplayInjection scope(input);
        while (m_NextEvent < m_Data.Events.size() && m_Data.Events[m_NextEvent].Frame <= frame)
        {
            InjectEvent(input, m_Data.Events[m_NextEvent]);
            ++m_NextEvent;
        }
        if (frame >= m_PlayedFrames)
        {
            m_PlayedFrames = frame + 1;
        }
        return true;
    }

    void InputReplayPlayer::Stop(InputSystem& input, const char* reason)
    {
        if (!m_bActive)
        {
            return;
        }
        {
            // 取消の通知先が例外を出しても、入力機器からの受付を再開する。
            struct RestoreLiveInput
            {
                InputSystem& Input;
                bool& Active;
                ~RestoreLiveInput()
                {
                    Input.SetLiveInputBlocked(false);
                    Active = false;
                }
            } restore{input, m_bActive};
            ReleaseReplayInput(input);
        }
        LOG_INFO("INPUT_REPLAY_END played=%u frames=%u reason=%s", m_PlayedFrames, m_Data.FrameCount, reason);
    }
} // namespace NorvesLib::Core::Input

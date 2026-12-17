// 注入と経過時間を一時保存し、完了したフレームだけを記録ファイルに書き出す。
#include "Input/InputRecorder.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Input
{
    InputRecorder::~InputRecorder()
    {
        if (IsRecording())
        {
            m_Writer.Close();
            LOG_WARNING("入力の記録が完了しなかったため、end 行を付けずにファイルを閉じました");
        }
    }

    bool InputRecorder::Begin(const Container::String& path, const InputReplayHeader& header, Container::String& outError)
    {
        if (IsRecording())
        {
            outError = "すでに入力を記録しています";
            return false;
        }
        if (!m_Writer.Create(path, outError))
        {
            LOG_ERROR("入力の記録ファイルを作成できません。%s", outError.c_str());
            return false;
        }

        m_bHasFrame = false;
        m_Pending.clear();
        m_PendingEvents = 0;
        m_WrittenEvents = 0;
        AppendInputReplayHeader(m_Pending, header);
        if (!WritePending())
        {
            outError = "入力の記録ファイルにヘッダを書き込めません";
            return false;
        }
        LOG_INFO("INPUT_RECORD_START path=%s", path.c_str());
        return true;
    }

    bool InputRecorder::WritePending()
    {
        if (!m_Pending.empty() && !m_Writer.Write(m_Pending))
        {
            m_Writer.Close();
            m_bHasFrame = false;
            LOG_ERROR("ファイルに書き込めなかったため、入力の記録を停止しました");
            return false;
        }

        m_WrittenEvents += m_PendingEvents;
        m_PendingEvents = 0;
        m_Pending.clear();
        return true;
    }

    void InputRecorder::BeginFrame(uint32_t frame)
    {
        if (!IsRecording() || !WritePending())
        {
            return;
        }
        m_Frame = frame;
        m_bHasFrame = true;
    }

    void InputRecorder::RecordFrameDelta(uint32_t frame, int64_t deltaNanoseconds)
    {
        if (m_bHasFrame && frame == m_Frame)
        {
            AppendInputReplayFrameDelta(m_Pending, frame, deltaNanoseconds);
        }
    }

    bool InputRecorder::End(uint32_t frameCount)
    {
        if (!IsRecording())
        {
            return false;
        }
        if (m_bHasFrame && m_Frame >= frameCount)
        {
            m_Pending.clear();
            m_PendingEvents = 0;
        }
        m_bHasFrame = false;
        AppendInputReplayEnd(m_Pending, frameCount);
        if (!WritePending())
        {
            return false;
        }
        m_Writer.Close();
        LOG_INFO("INPUT_RECORD_END frames=%u events=%u", frameCount, m_WrittenEvents);
        return true;
    }

    void InputRecorder::RecordEvent(InputReplayEvent event)
    {
        if (m_bHasFrame)
        {
            event.Frame = m_Frame;
            AppendInputReplayEvent(m_Pending, event);
            ++m_PendingEvents;
        }
    }

    void InputRecorder::OnKeyInjected(KeyCode code, InputAction action)
    {
        RecordEvent({.Kind = EInputReplayEventKind::Key, .Key = code, .Action = action});
    }

    void InputRecorder::OnMouseButtonInjected(MouseButton button, InputAction action, float x, float y)
    {
        RecordEvent({.Kind = EInputReplayEventKind::MouseButton, .Button = button, .Action = action, .X = x, .Y = y});
    }

    void InputRecorder::OnMouseMoveInjected(float x, float y, bool accumulateDelta)
    {
        RecordEvent({.Kind = EInputReplayEventKind::MouseMove, .X = x, .Y = y, .bAccumulateDelta = accumulateDelta});
    }

    void InputRecorder::OnMouseScrollInjected(float vertical, float horizontal)
    {
        RecordEvent({.Kind = EInputReplayEventKind::MouseScroll, .X = vertical, .Y = horizontal});
    }

    void InputRecorder::OnRawMouseDeltaInjected(float x, float y)
    {
        RecordEvent({.Kind = EInputReplayEventKind::RawMouseDelta, .X = x, .Y = y});
    }

    void InputRecorder::OnGamepadStateInjected(uint8_t slot, const GamepadState& state, EGamepadSampleMode mode)
    {
        RecordEvent({.Kind = EInputReplayEventKind::Gamepad, .Slot = slot, .GamepadMode = mode, .Gamepad = state});
    }

    void InputRecorder::OnCharInjected(uint32_t codepoint)
    {
        RecordEvent({.Kind = EInputReplayEventKind::Char, .Codepoint = codepoint});
    }

    void InputRecorder::OnReleaseAllInjected()
    {
        RecordEvent({.Kind = EInputReplayEventKind::ReleaseAll});
    }

    void InputRecorder::OnAbsoluteMouseTrackingResetInjected()
    {
        RecordEvent({.Kind = EInputReplayEventKind::MouseReset});
    }
} // namespace NorvesLib::Core::Input

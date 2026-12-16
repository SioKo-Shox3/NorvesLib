// InputSystem が受けた注入をフレームごとにまとめ、.nvinput に記録する。
#pragma once

#include "Input/InputReplayFile.h"
#include "Input/InputSystem.h"

namespace NorvesLib::Core::Input
{
    // GameThread 専用。呼び出し側で InputSystem に登録し、破棄前に登録を外す。
    class InputRecorder final : public IInputInjectionObserver
    {
    public:
        // End せずに破棄すると、未完の記録と分かるように end 行を付けずに閉じる。
        ~InputRecorder() override;

        // ファイルを作り直してヘッダを書く。失敗時は outError に理由を返す。
        bool Begin(const Container::String& path, const InputReplayHeader& header, Container::String& outError);
        // 書き込みに失敗した場合も false になる。
        bool IsRecording() const { return m_Writer.IsOpen(); }

        // 直前のフレームを書き出し、以後の注入を frame にまとめる。
        void BeginFrame(uint32_t frame);
        // fixed_dt none のとき、現在のフレームの経過時間をナノ秒で記録する。
        void RecordFrameDelta(uint32_t frame, int64_t deltaNanoseconds);
        // 途中のフレーム（番号が frameCount 以上）は捨て、残りと end 行を書いて閉じる。
        bool End(uint32_t frameCount);

        // 観測者は配送中に入れ子で発生した注入を受けない。
        // 最初の BeginFrame から End まで、検証前の引数を受け取った順に記録する。
        void OnKeyInjected(KeyCode code, InputAction action) override;
        void OnMouseButtonInjected(MouseButton button, InputAction action, float x, float y) override;
        void OnMouseMoveInjected(float x, float y, bool accumulateDelta) override;
        void OnMouseScrollInjected(float vertical, float horizontal) override;
        void OnRawMouseDeltaInjected(float x, float y) override;
        void OnGamepadStateInjected(uint8_t slot, const GamepadState& state, EGamepadSampleMode mode) override;
        void OnCharInjected(uint32_t codepoint) override;
        void OnReleaseAllInjected() override;
        void OnAbsoluteMouseTrackingResetInjected() override;

    private:
        void RecordEvent(InputReplayEvent event);
        bool WritePending();

        TextFileWriter m_Writer;
        Container::String m_Pending;
        uint32_t m_Frame = 0;
        uint32_t m_PendingEvents = 0;
        uint32_t m_WrittenEvents = 0;
        bool m_bHasFrame = false;
    };
} // namespace NorvesLib::Core::Input

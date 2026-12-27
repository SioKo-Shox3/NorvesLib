#pragma once

// ---------------------------------------------------------------------------
// デバッグの道具（ポーズ・1 歩・フリーカメラ・シェーダーの再読み込み）の押下の立ち上がりを受け取る
//
// 最上位の入力の文脈に関わらず、Debug の文脈の割り当てを入力の対応表と同じ評価核で評価する。
// アクション全体が押された瞬間を次の読み取りまで保持し、入力イベントは下位にも伝える。
// 開発ビルドだけ。
// ---------------------------------------------------------------------------

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Input/IInputController.h"
#include "Core/Public/Input/InputActionRuntime.h"
#include "Core/Public/Input/InputRouter.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Core::Input
{
    class InputBindingSet;
    struct InputActionDefinition;
} // namespace NorvesLib::Core::Input

namespace Game::Debug
{
    class DebugToolInput final : public NorvesLib::Core::Input::IInputController
    {
    public:
        /// 入力の受け手の順位。ゲーム・入力の対応表（PriorityGame）とフリーカメラの上書きより上、製品の UI より下
        static constexpr int32_t kInputPriority = NorvesLib::Core::Input::InputRouter::PriorityGame + 200;

        /// 道具（Debug の文脈のアクション DebugPause・DebugStep・DebugFreeCamera・ReloadShaders と同じ並び）
        enum class ETool : uint8_t
        {
            Pause,
            Step,
            FreeCamera,
            ReloadShaders,
            Count
        };

        DebugToolInput() = default;
        /// Unregister を呼ぶ
        ~DebugToolInput() override;
        DebugToolInput(const DebugToolInput&) = delete;
        DebugToolInput& operator=(const DebugToolInput&) = delete;
        DebugToolInput(DebugToolInput&&) = delete;
        DebugToolInput& operator=(DebugToolInput&&) = delete;

        /// Debug の文脈の設定で評価核を構成し、入力の受け手を登録する。
        /// bindings は登録中に借用し、評価のたびに現在の割り当てを引き直す。
        void Register(NorvesLib::Core::Engine::Engine& engine, const NorvesLib::Core::Input::InputBindingSet* bindings);
        /// 登録を外して入力状態を取り消す（何度呼んでもよい）。
        void Unregister();

        /// 生の入力状態を変えずにルーターで取り消しを配る間、道具の押下状態を保つ。
        class ScopedPreserveStateOnReset
        {
        public:
            explicit ScopedPreserveStateOnReset(DebugToolInput* input);
            ~ScopedPreserveStateOnReset();

            ScopedPreserveStateOnReset(const ScopedPreserveStateOnReset&) = delete;
            ScopedPreserveStateOnReset& operator=(const ScopedPreserveStateOnReset&) = delete;

        private:
            DebugToolInput* const m_Input;
        };

        /// 届かなかった離しを現在の入力状態から反映する。押下の印は追加しない。
        void Update();
        /// 前に読んでからアクション全体の押下が立ち上がったかを返し、印を消す。
        bool ConsumePressed(ETool tool);

        /// キーの状態を更新し、修飾の変化も含めて全道具を再評価する。
        bool OnKey(const NorvesLib::Core::Input::KeyEvent& event) override;
        /// マウスボタンの状態を更新し、全道具を再評価する。
        bool OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event) override;
        /// ゲームパッドのボタン状態を更新し、全道具を再評価する。
        bool OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event) override;
        /// ライブのパッド入力を受けて、軸やトリガーも含めて全道具を再評価する。
        bool OnGamepadSample(const NorvesLib::Core::Input::GamepadSampleEvent& event) override;
        /// マウスの生の移動量を全道具の評価核に渡す。
        bool OnMouseRawMove(const NorvesLib::Core::Input::MouseRawMoveEvent& event) override;
        /// ホイールの移動量を全道具の評価核に渡す。
        bool OnMouseScroll(const NorvesLib::Core::Input::MouseScrollEvent& event) override;
        /// 切断されたパッドの押下状態を忘れ、全道具を再評価する。
        void OnGamepadConnection(const NorvesLib::Core::Input::GamepadConnectionEvent& event) override;
        /// 保持区間の外で、押下状態と未読の印を取り消す。
        void OnInputReset() override;
        /// フォーカスが切り替わったら入力状態を初期化する。
        void OnInputFocusChanged(bool focused) override;
        /// 入力ルーターに表示する受け手の名前を返す。
        const char* DebugName() const override { return "DebugToolInput"; }

    private:
        struct ToolState
        {
            NorvesLib::Core::Input::InputActionRuntime Runtime;
            bool bConfigured = false;
            bool bPressed = false;

            /// 必要に応じて押下の印を保持し、評価核の一時的な印だけを消す。
            void FinishEvaluation(bool bRecordPressed);
        };

        /// 登録済みで、フォーカスがあり、対応表が入力を止めていないかを返す。
        bool CanReceiveInput() const;
        /// 保持区間に関わらず押下状態と未読の印を取り消す。
        void ResetInputState();
        /// Debug の文脈にある道具の現在のアクション定義を引く。
        const NorvesLib::Core::Input::InputActionDefinition* FindAction(ETool tool) const;
        /// 対応表と同じ評価核で全道具の押下状態を同期する。
        void SyncButtons(const NorvesLib::Core::Input::InputState& raw, bool bRecordPressed);
        /// 相対入力の両成分を全道具の評価核に渡し、押下の印を保持する。
        void AccumulateRelative(NorvesLib::Core::Input::EInputBindingSource kind, float x, float y);

        NorvesLib::Core::Engine::Engine* m_RegisteredEngine = nullptr;
        const NorvesLib::Core::Input::InputBindingSet* m_Bindings = nullptr;
        NorvesLib::Core::Input::InputArmedState m_Armed;
        ToolState m_Tools[static_cast<size_t>(ETool::Count)];
        uint32_t m_PreserveStateOnResetDepth = 0;
    };
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

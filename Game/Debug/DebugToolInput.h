#pragma once

// ---------------------------------------------------------------------------
// デバッグの道具（ポーズ・1 歩・フリーカメラ）の押下を、入力の文脈に関わらず受け取る受け手
//
// 押し方は入力の対応表の Debug の文脈のアクション（DebugToolActions）が決める。対応表はいちばん上の文脈のアクションしか
// 進めないので、Gameplay・Menu などが上に積まれた場面では Debug の文脈のアクションが届かない。この受け手は、Debug の文脈の
// 同じアクションに割り当てられたキーやボタンの押下を、消費せずに覚えておく。
// 開発ビルドだけ。
// ---------------------------------------------------------------------------

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Input/IInputController.h"
#include "Core/Public/Input/InputArmedState.h"
#include "Core/Public/Input/InputBindingTypes.h"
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
} // namespace NorvesLib::Core::Input

namespace Game::Debug
{
    class DebugToolInput final : public NorvesLib::Core::Input::IInputController
    {
    public:
        /// 入力の受け手の順位。ゲーム・入力の対応表（PriorityGame）とフリーカメラの上書きより上、製品の UI より下
        static constexpr int32_t kInputPriority = NorvesLib::Core::Input::InputRouter::PriorityGame + 200;

        /// 道具（Debug の文脈のアクション DebugPause・DebugStep・DebugFreeCamera と同じ並び）
        enum class ETool : uint8_t
        {
            Pause,
            Step,
            FreeCamera,
            Count
        };

        DebugToolInput() = default;
        /// Unregister を呼ぶ
        ~DebugToolInput() override;
        DebugToolInput(const DebugToolInput&) = delete;
        DebugToolInput& operator=(const DebugToolInput&) = delete;
        DebugToolInput(DebugToolInput&&) = delete;
        DebugToolInput& operator=(DebugToolInput&&) = delete;

        /// 入力の受け手を登録する。bindings は Debug の文脈の割り当てを引く入力の設定の今の割り当て
        /// （借用。登録の間は生きていること。割り当てが変わっても押下のたびに引き直す）
        void Register(NorvesLib::Core::Engine::Engine& engine, const NorvesLib::Core::Input::InputBindingSet* bindings);
        /// 登録を外す（何度呼んでもよい）
        void Unregister();

        /// 前に読んでからこの道具に割り当てられたキーやボタンが押されたか。読んだら消す
        bool ConsumePressed(ETool tool);

        bool OnKey(const NorvesLib::Core::Input::KeyEvent& event) override;
        bool OnMouseButton(const NorvesLib::Core::Input::MouseButtonEvent& event) override;
        bool OnGamepadButton(const NorvesLib::Core::Input::GamepadButtonEvent& event) override;
        void OnInputReset() override;
        const char* DebugName() const override { return "DebugToolInput"; }

    private:
        bool CanReceiveInput() const;
        void RecordPressed(const NorvesLib::Core::Input::InputPhysicalSource& source);
        /// 押下元と現在の修飾が、Debug の文脈の道具の割り当てに合うか
        bool MatchesBinding(ETool tool,
                            const NorvesLib::Core::Input::InputPhysicalSource& source,
                            NorvesLib::Core::Input::InputModifierMask modifiers) const;

        NorvesLib::Core::Engine::Engine* m_RegisteredEngine = nullptr;
        const NorvesLib::Core::Input::InputBindingSet* m_Bindings = nullptr;
        NorvesLib::Core::Input::InputArmedState m_ArmedKeys;
        bool m_bPressed[static_cast<size_t>(ETool::Count)] = {};
    };
} // namespace Game::Debug

#endif // NORVES_BUILD_DEVELOPMENT

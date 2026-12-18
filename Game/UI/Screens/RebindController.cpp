// ゲーム操作のボタンごとに、キーボードかマウスの最初の割り当てを変更する。
#include "RebindController.h"
#include "Engine/Engine.h"
#include "Input/GameInputActions.h"
#include "Input/InputGlyphResolver.h"

namespace Game::UI
{
    using namespace NorvesLib::Core;
    namespace CoreInput = NorvesLib::Core::Input;

    namespace
    {
        Identity MakeActionLabelKey(Identity action)
        {
            Container::AnsiString key = "input.action.";
            for (char c : action.GetView())
            {
                key.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
            }
            return Identity(key);
        }

        // 対象がなければ、ほかの装置の割り当てを残して末尾に追加する。
        size_t FindKeyboardMouseSlot(const CoreInput::InputActionDefinition& action)
        {
            for (size_t i = 0; i < action.Bindings.size(); ++i)
            {
                if (CoreInput::InputGlyphResolver::IsSourceForDevice(
                        action.Bindings[i].Source.Kind, CoreInput::EInputDeviceKind::KeyboardMouse))
                {
                    return i;
                }
            }
            return action.Bindings.size();
        }
    } // namespace

    void RebindController::Attach(Game::Input::GameInputSettings& settings)
    {
        Detach();
        m_Settings = &settings;
        Refresh();
    }

    void RebindController::Detach()
    {
        Cancel();
        m_Settings = nullptr;
        m_Entries.clear();
    }

    void RebindController::Refresh()
    {
        m_Entries.clear();
        if (!m_Settings)
        {
            return;
        }

        const auto* context = m_Settings->GetConfiguration().Current.FindContext(InputActions::GameplayContext);
        if (!context)
        {
            return;
        }

        for (const auto& action : context->Actions)
        {
            if (action.Settings.Type != CoreInput::EInputMappingValueType::Button)
            {
                continue;
            }

            auto& entry = m_Entries.emplace_back();
            entry.Action = action.Id;
            entry.LabelKey = MakeActionLabelKey(action.Id);
            const size_t slot = FindKeyboardMouseSlot(action);
            if (slot < action.Bindings.size())
            {
                entry.bAssigned = true;
                CoreInput::InputGlyphResolver::BuildGlyphId(action.Bindings[slot].Source, entry.BindingText);
            }
        }
    }

    bool RebindController::Begin(size_t index)
    {
        if (!m_Settings || !Engine::GEngine || IsCapturing() || index >= m_Entries.size())
        {
            return false;
        }

        // 一覧を作った後に設定が変わっていても、現在の割り当て順を使う。
        const auto* action = m_Settings->GetConfiguration().Current.FindAction(
            InputActions::GameplayContext, m_Entries[index].Action);
        if (!action || action->Settings.Type != CoreInput::EInputMappingValueType::Button)
        {
            return false;
        }

        using CoreInput::EInputBindingSource;
        using CoreInput::InputRebindSourceBit;
        CoreInput::InputRebindCaptureOptions options;
        options.AllowedSources = InputRebindSourceBit(EInputBindingSource::Key) |
                                 InputRebindSourceBit(EInputBindingSource::MouseButton) |
                                 InputRebindSourceBit(EInputBindingSource::MouseWheel);
        return m_Settings->BeginRebindCapture(Engine::GEngine->GetInputRebindCapture(),
            InputActions::GameplayContext, action->Id, FindKeyboardMouseSlot(*action), {}, m_Request, options);
    }

    void RebindController::Cancel()
    {
        if (IsCapturing() && Engine::GEngine)
        {
            Engine::GEngine->GetInputRebindCapture().Cancel(m_Request.GetCaptureRequestId());
        }
        m_Request = {};
    }

    ERebindTickResult RebindController::Tick()
    {
        if (!IsCapturing())
        {
            return ERebindTickResult::None;
        }

        auto* engine = Engine::GEngine;
        if (!engine)
        {
            Cancel();
            return ERebindTickResult::Failed;
        }

        using Game::Input::EGameInputRebindApplyResult;
        const auto result = m_Settings->ApplyRebindCapture(
            engine->GetInputMapper(), engine->GetInputRebindCapture(), m_Request);
        switch (result)
        {
        case EGameInputRebindApplyResult::Pending:
            return ERebindTickResult::None;
        case EGameInputRebindApplyResult::Cancelled:
            m_Request = {};
            return ERebindTickResult::Cancelled;
        case EGameInputRebindApplyResult::Applied:
        {
            m_Request = {};
            // 保存に失敗しても変更は適用済みなので、一覧を更新する。
            const bool saved = m_Settings->Save().Success;
            Refresh();
            return saved ? ERebindTickResult::Applied : ERebindTickResult::Failed;
        }
        case EGameInputRebindApplyResult::Stale:
        case EGameInputRebindApplyResult::Invalid:
            // 設定が先に変わった場合、入力の待ち受けが続いていることがある。
            Cancel();
            Refresh();
            return ERebindTickResult::Failed;
        }
        return ERebindTickResult::Failed;
    }
} // namespace Game::UI

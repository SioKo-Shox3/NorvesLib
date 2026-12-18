// 近くの操作対象に応じて、入力のグリフと操作案内を画面に表示する。
#pragma once

#include "Core/Public/Container/String.h"
#include "Core/Public/Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class StringTable;
}

namespace NorvesLib::Core::UI
{
    class UiSystem;
}

namespace NorvesLib::Modules::Gameplay::World
{
    struct InteractionPrompt;
    class InteractionService;
}

namespace Game::UI
{
    /// 画面に操作案内を描く HUD。GameThread 専用。
    /// ワールドの位置に案内を出すときは、対象の Entity に InputPromptComponent を付ける。
    class InteractionPromptHud
    {
    public:
        InteractionPromptHud() = default;
        ~InteractionPromptHud() { Detach(); }
        InteractionPromptHud(const InteractionPromptHud&) = delete;
        InteractionPromptHud& operator=(const InteractionPromptHud&) = delete;

        /// サービスと文字列表は Detach まで借りる。
        void Attach(NorvesLib::Modules::Gameplay::World::InteractionService& service, NorvesLib::Core::StringTable& strings);
        void Detach();
        void Draw(NorvesLib::Core::UI::UiSystem& ui);

    private:
        using InteractionPrompt = NorvesLib::Modules::Gameplay::World::InteractionPrompt;

        void OnPromptChanged(const InteractionPrompt& previous, const InteractionPrompt& next);
        void OnLanguageChanged(NorvesLib::Core::Container::AnsiStringView language);
        void RebuildText();
        void ClearPrompt();

        NorvesLib::Modules::Gameplay::World::InteractionService* m_Service = nullptr;
        NorvesLib::Core::StringTable* m_Strings = nullptr;
        NorvesLib::Core::EntityHandle m_Interactable;
        NorvesLib::Core::Container::String m_PromptTextKey;
        NorvesLib::Core::Container::AnsiString m_Text;
    };
} // namespace Game::UI

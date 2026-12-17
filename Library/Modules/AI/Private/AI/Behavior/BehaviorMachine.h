// 親と子の状態を管理し、現在の葉の行動を個体ごとに実行する。
#pragma once

#include "AI/Behavior/BehaviorTypes.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstddef>

namespace NorvesLib::Modules::AI
{
    class BehaviorFactoryRegistry;
    struct BehaviorMachineDefinition;

    /// 破棄時は判断材料がないため Exit を呼ばない。呼び出し側で先に Shutdown すること。
    /// 行動の Enter / Update / Exit からも Shutdown や Rebuild を呼べる。
    /// Step 中に外した状態は、その Step の終わりに解放する。
    class BehaviorMachine
    {
    public:
        BehaviorMachine();
        ~BehaviorMachine();
        BehaviorMachine(const BehaviorMachine&) = delete;
        BehaviorMachine& operator=(const BehaviorMachine&) = delete;

        /// 初期状態への要求を積み、最初の Step で入る。稼働中の機械には Rebuild を使う。
        bool Build(Core::Container::TSharedPtr<const BehaviorMachineDefinition> definition,
                   const BehaviorFactoryRegistry& registry, Core::Container::String& error);

        /// 親と子の名前を引き継ぐ。同名でも今の行動を Exit し、次の Step で Enter し直す。
        /// 新しい行動を作れなければ、現在の機械と保留中の要求をそのまま残す。
        bool Rebuild(Core::Container::TSharedPtr<const BehaviorMachineDefinition> definition,
                     const BehaviorFactoryRegistry& registry, BrainContext& context, Core::Container::String& error);

        /// 判断を一度行う。行動からの遷移要求は次の Step で適用する。
        BehaviorOutput Step(BrainContext& context, float dt);
        void Shutdown(BrainContext& context);

        bool IsBuilt() const { return m_Runtime != nullptr; }
        /// 親と子を「/」で区切る。子がなければ親の名前だけ、開始前は空文字列を返す。
        Core::Container::String GetCurrentStateName() const;
        Core::Identity GetCurrentParentName() const;
        Core::Identity GetCurrentChildName() const;
        /// 葉の Enter で 0 に戻し、各 Update の直前に dt を加えた秒数を返す。
        float GetTimeInState() const;
        /// 構築以降、すでに終了した子も含めて親と子が拒否した要求の合計を返す。
        size_t GetRejectedRequestCount() const;

    private:
        struct Runtime;
        Core::Container::TUniquePtr<Runtime> m_Runtime;
        Core::Container::VariableArray<Core::Container::TUniquePtr<Runtime>> m_RetiredRuntimes;
        bool m_bStepping = false;
    };
} // namespace NorvesLib::Modules::AI

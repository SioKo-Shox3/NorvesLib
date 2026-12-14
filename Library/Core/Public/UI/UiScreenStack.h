// 画面を積む要求を Tick で反映し、ポーズ、入力文脈、カーソル要求の変化を通知する。
#pragma once

#include "Container/VariableArray.h"
#include "UI/UiInputTypes.h"

namespace NorvesLib::Core::Engine
{
    class SimulationPauseState;
}

namespace NorvesLib::Core::UI
{
    class IUiHost;
    class UiScreen;

    /// GameThread 専用。画面は借用するため、所有者は破棄前に RemoveNow で外す。
    /// Request* は ApplyPending で順に反映し、
    /// 入力の配送の中で OnEnter、OnLeave やホストの呼び出しを起こさない。
    class UiScreenStack
    {
    public:
        UiScreenStack() = default;
        ~UiScreenStack();
        UiScreenStack(const UiScreenStack&) = delete;
        UiScreenStack& operator=(const UiScreenStack&) = delete;

        void SetHost(IUiHost* host);
        IUiHost* GetHost() const;
        /// 借用。nullptr で外す。
        void BindPauseState(Engine::SimulationPauseState* pauseState);

        void RequestPush(UiScreen& screen);
        void RequestRemove(UiScreen& screen);
        void RequestPop();
        void RequestClear();
        /// 入力の配送の外で今すぐ外す（GameMode の Leave や破棄の前）。
        void RemoveNow(UiScreen& screen);
        void ApplyPending();

        /// 上から順に OnAction を呼び、最初の bBlocksInput の画面で止める。表示だけの画面は飛ばす。受けたら true。
        bool DispatchAction(UiAction action);

        bool IsModalOpen() const;
        bool IsPauseRequested() const;
        bool IsCursorRequested() const;
        /// 一番上の bBlocksInput の画面のスコープ。無ければ 0。
        uint32_t GetInputScopeFloor() const;

        size_t GetCount() const;
        UiScreen& GetAt(size_t index) const; ///< 0 が一番下。
        uint32_t GetScopeAt(size_t index) const;
        /// 非モーダルでカーソルを出さない画面は表示だけで、入力を受けない。
        bool AcceptsInputAt(size_t index) const;
        UiScreen* GetTop() const;
        bool Contains(const UiScreen& screen) const;

    private:
        struct Entry
        {
            UiScreen* Screen = nullptr;
            uint32_t Scope = 0;
            bool bPausesSimulation = false;
            bool bBlocksInput = false;
            bool bShowsCursor = false;
        };
        enum class ERequestType : uint8_t { Push, Remove, Pop, Clear };
        struct Request
        {
            ERequestType Type = ERequestType::Push;
            UiScreen* Screen = nullptr;
        };

        size_t FindScreenIndex(const UiScreen& screen) const;
        void LeaveAt(size_t index);
        void NotifyAggregates();
        void SetPausePushed(bool bRequested);

        Container::VariableArray<Entry> m_Entries;
        Container::VariableArray<Request> m_Pending;
        size_t m_NextRequest = 0; ///< 反映中に RemoveNow が取り消せるのは、この添字以降の要求。
        IUiHost* m_Host = nullptr;
        Engine::SimulationPauseState* m_PauseState = nullptr;
        uint32_t m_NextScope = 1;
        bool m_bPausePushed = false;
        bool m_bModalNotified = false;
        bool m_bPauseNotified = false;
        bool m_bCursorNotified = false;
    };
} // namespace NorvesLib::Core::UI

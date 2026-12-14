// ストアのオーバーレイが開いている間だけ World のポーズを要求する。
#pragma once

namespace NorvesLib::Core::Engine
{
    class SimulationPauseState;
}

namespace NorvesLib::Modules::Store
{
    class IStoreService;

    /**
     * @brief GameThread 専用。オーバーレイの開閉に合わせて Dialog のポーズ要求を一つだけ管理する。
     * @details Menu は UI が画面の積み重ねをまとめて一度だけ要求するため、ここでは使わない。
     */
    class StoreOverlayPauseLink
    {
    public:
        StoreOverlayPauseLink() = default;
        StoreOverlayPauseLink(const StoreOverlayPauseLink&) = delete;
        StoreOverlayPauseLink& operator=(const StoreOverlayPauseLink&) = delete;
        ~StoreOverlayPauseLink();

        /** @brief 開閉通知を購読し、すでに開いている場合もポーズを要求する。 */
        void Bind(IStoreService& service, Core::Engine::SimulationPauseState& pauseState);

        /** @brief 購読を解除し、自分のポーズ要求が残っていれば取り下げる。 */
        void Unbind();
        [[nodiscard]] bool IsPushed() const { return m_bPushed; }

    private:
        void HandleOverlayActiveChanged(bool bActive);

        IStoreService* m_Service = nullptr;
        Core::Engine::SimulationPauseState* m_PauseState = nullptr;
        bool m_bPushed = false;
    };
}

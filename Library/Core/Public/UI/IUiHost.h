// UI の入力文脈、ポーズ、カーソル要求の変化を Game に通知する。
#pragma once

namespace NorvesLib::Core::UI
{
    class UiSystem;

    class IUiHost
    {
    public:
        virtual ~IUiHost() = default;
        /// 入力を遮る画面（bBlocksInput）が 0→1 個で true、1→0 個で false を 1 回ずつ受ける。
        /// UiSystem::Tick の中（入力の配送の外）から呼ぶ。Game は true で InputMapper の Menu 文脈を積んで
        /// InputSystem::ReleaseAll を呼び、false で文脈を外す。
        virtual void OnInputContextChanged(bool bModal) = 0;
        /// ポーズする画面（bPausesSimulation）が 0→1 個で true、1→0 個で false。
        /// SimulationPauseState の Menu の理由は画面の積みが積むので、ここで重ねて積まない。
        virtual void OnSimulationPauseChanged(bool bPaused) { (void)bPaused; }
        /// カーソルを出す画面（bShowsCursor）が 0→1 個で true、1→0 個で false。
        virtual void OnCursorRequestChanged(bool bVisible) { (void)bVisible; }
        /// UiSystem::Tick が各画面の OnTick と HUD チャンネルの更新後に HUD の層を選び、毎フレーム 1 回呼ぶ。
        /// 表示だけを描き、操作できる部品は登録しない。
        virtual void OnDrawHud(UiSystem& ui) { (void)ui; }
    };
} // namespace NorvesLib::Core::UI

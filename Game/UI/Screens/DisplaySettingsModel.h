// 設定画面で選んだ表示設定を保持し、連続した変更をまとめて窓に反映する。
#pragma once

#include "Container/VariableArray.h"
#include "Engine/DisplaySettings.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Save
{
    class SettingsStore;
} // namespace NorvesLib::Core::Save

namespace Game::UI
{
    /// フレームレートの上限の候補（fps）。0 は無制限。候補は調整用の仮の値。
    inline constexpr uint32_t kFrameRateLimitChoices[] = {0, 30, 60, 120, 144};
    /// 最後の変更から反映までの待ち時間（秒）。0.3 秒は仮の値。
    inline constexpr float kDisplayApplyDebounceSeconds = 0.3f;

    /// GameThread 専用。Attach で借りた保存先は Detach まで有効に保つ。
    class DisplaySettingsModel
    {
    public:
        /// 現在の表示設定とモニター・解像度の候補を読み直す。store が null なら保存しない。
        void Attach(NorvesLib::Core::Save::SettingsStore* store);
        /// Flush を呼んでから保存先を外す。主窓が最小化中なら保留中の変更を保存先にだけ渡す。
        /// Detach だけでは settings.json に書き出さない。保存する場合は Detach の前に
        /// Flush、保存先の Save の順に呼び、保存に成功したら MarkSaved を呼ぶ。
        void Detach();
        /// 主窓があり、表示設定を変更できるか。
        bool IsAvailable() const;

        bool IsBorderless() const;
        void SetBorderless(bool bBorderless);

        size_t GetMonitorCount() const;
        /// 選択中のモニターの番号。候補がなければ 0。
        size_t GetMonitorIndex() const;
        /// 候補の範囲外なら全項目が 0 の値を返す。
        NorvesLib::Core::Engine::MonitorInfo GetMonitor(size_t index) const;
        /// 正なら次、負なら前のモニターを選ぶ。両端は循環し、候補が 1 つ以下なら何もしない。
        void CycleMonitor(int direction);

        /// ウィンドウ表示では窓の実寸を返す。実寸を取得できないときや表示方式・モニターの変更中は、作業領域に収めた要求寸法を返す。
        /// 解像度を選んだ後は選択した寸法を、ボーダレスでは選択中のモニターの大きさを返す。
        NorvesLib::Core::Engine::ClientSize GetResolution() const;
        /// ウィンドウ表示で、表示中の寸法と異なる候補があるか。
        bool CanChangeResolution() const;
        /// 正なら次、負なら前の解像度を選ぶ。表示中の寸法が候補にないときは先頭を選ぶ。
        void CycleResolution(int direction);

        bool GetVSync() const;
        void SetVSync(bool bVSync);

        uint32_t GetFrameRateLimit() const;
        /// kFrameRateLimitChoices を順に選ぶ。現在の値が候補になければ先頭を選ぶ。
        void CycleFrameRateLimit(int direction);

        // 起動引数で表示方式を上書きしても、選択中の設定と実際の表示状態は分けて扱う。
        NorvesLib::Core::Engine::DisplayHdrStatus GetHdrStatus() const;
        NorvesLib::Core::Engine::DisplayHdrMode GetHdrMode() const { return m_Pending.HdrMode; }
        void CycleHdrMode(int direction);
        bool CanChangePaperWhite() const;
        float GetPaperWhiteNits() const { return m_Pending.PaperWhiteNits; }
        /// 自動（0）と範囲内の 20 nit 刻みの値を順に選ぶ。
        void CyclePaperWhite(int direction);

        /// 変更の保留がないときは、ウィンドウの実寸が変われば表示と候補を更新する。
        /// 保留中は最後の変更から実時間で kDisplayApplyDebounceSeconds 秒たったら反映する。最小化の間は何もしない。
        void Tick(float realDeltaSeconds);
        /// 保留中の変更をすぐに窓に反映し、成功したら保存先に渡す。
        /// 主窓が最小化中なら、選んだ値を先に保存先に渡し、窓への反映は復元まで保留する。
        void Flush();

        bool IsDirty() const { return m_bDirty; }
        /// 保存先へ書き出した後に呼び、変更の印を消す。
        void MarkSaved() { m_bDirty = false; }

    private:
        void RebuildResolutions();
        void MarkPending();
        void UpdateStore();

        NorvesLib::Core::Engine::DisplaySettings m_Pending;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Engine::MonitorInfo> m_Monitors;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Engine::ClientSize> m_Resolutions;
        NorvesLib::Core::Engine::ClientSize m_CurrentResolution;
        NorvesLib::Core::Save::SettingsStore* m_Store = nullptr;
        float m_SecondsSinceChange = 0.0f;
        bool m_bPending = false;
        bool m_bResolutionSelected = false;
        // 反映を待つ間に操作できなくなっても、画面で変更した項目は保存する。
        bool m_bHdrModeEdited = false;
        bool m_bPaperWhiteEdited = false;
        bool m_bDirty = false;
    };
} // namespace Game::UI

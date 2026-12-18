// 設定画面から音量・言語・UI の倍率を読み書きする。
#pragma once

#include "Text/IdentityPool.h"
#include <cstdint>

namespace NorvesLib::Core
{
    class StringTable;

    namespace Save
    {
        class SettingsStore;
    }

    namespace UI
    {
        class UiSystem;
    }
} // namespace NorvesLib::Core

namespace Game::UI
{
    enum class ESettingsVolume : uint8_t
    {
        Master,
        Effect,
        Ambience
    };

    /// GameThread 専用。Attach で借りた参照は Detach まで有効に保つ。
    class SettingsModel
    {
    public:
        void Attach(NorvesLib::Core::Save::SettingsStore* store, NorvesLib::Core::UI::UiSystem& ui,
                    NorvesLib::Core::StringTable& strings);
        /// 保存は行わない。変更を残す場合は、先に保存先を保存して MarkSaved を呼ぶ。
        void Detach();
        bool HasStore() const { return m_Store != nullptr; }

        float GetVolume(ESettingsVolume volume) const;
        void SetVolume(ESettingsVolume volume, float value);

        // UserSettings に倍率の欄がないため、UI の倍率は保存しない。
        float GetUiScale() const;
        void SetUiScale(float scale);

        NorvesLib::Core::Identity GetLanguageLabelKey() const;
        /// 正なら次の言語、負なら前の言語に切り替える。
        bool CycleLanguage(int direction);

        bool IsDirty() const { return m_bDirty; }
        /// 保存先へ書き出した後に呼び、変更の印を消す。
        void MarkSaved() { m_bDirty = false; }

    private:
        NorvesLib::Core::Save::SettingsStore* m_Store = nullptr;
        NorvesLib::Core::UI::UiSystem* m_Ui = nullptr;
        NorvesLib::Core::StringTable* m_Strings = nullptr;
        bool m_bDirty = false;
    };
} // namespace Game::UI

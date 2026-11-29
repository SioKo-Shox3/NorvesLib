// アクションの現在の割当から、指定した入力装置のグリフを引く。
#pragma once

#include "Delegate/MulticastDelegate.h"
#include "Input/ActiveDeviceKind.h"
#include "Input/InputBindingSet.h"
#include "Resource/InputGlyphSet.h"

namespace NorvesLib::Core::Input
{
    /// 未割当のときにラベルへ出す文字列表のキー。
    inline constexpr Identity kInputUnassignedLabelKey = Identity::Literal("input.unassigned", sizeof("input.unassigned") - 1);

    struct InputGlyphRef
    {
        bool bAssigned = false;
        const InputGlyph* Glyph = nullptr; ///< グリフ表の変更・破棄まで有効。
        InputPhysicalSource Source;        ///< 割当があるときの入力源。
        Container::AnsiString GlyphId;     ///< 表にグリフがないときはラベルとして使える。
        Identity LabelKey = kInputUnassignedLabelKey; ///< 未割当のときだけ有効。
    };

    class InputGlyphResolver
    {
    public:
        InputGlyphResolver() = default;
        InputGlyphResolver(const InputBindingSet& bindings, const InputGlyphSet& glyphs);

        InputGlyphResolver(const InputGlyphResolver&) = delete;
        InputGlyphResolver& operator=(const InputGlyphResolver&) = delete;
        InputGlyphResolver(InputGlyphResolver&&) = delete;
        InputGlyphResolver& operator=(InputGlyphResolver&&) = delete;

        /// 割当とグリフ表を借用する。どちらも参照中は生存していること。
        void Bind(const InputBindingSet* bindings, const InputGlyphSet* glyphs);
        const InputGlyphSet* GetGlyphSet() const { return m_Glyphs; }
        /// 割当かグリフ表が変わったときに通知する。GameThread 専用。
        MulticastDelegate<>& OnBindingsChanged() { return m_OnBindingsChanged; }
        /// 割当の持ち主が変更を確定した後に GameThread で呼ぶ。
        void NotifyBindingsChanged() const;
        /// 呼び出し時点の割当順で、指定した装置に合う最初の入力源を使う。
        InputGlyphRef Resolve(Identity context, Identity action, EInputDeviceKind device) const;

        static bool IsSourceForDevice(EInputBindingSource kind, EInputDeviceKind device);
        /// 将来 Steam Input などで装置ごとのグリフの組を替えるときの差し替え点。
        static EInputGlyphFamily GetGlyphFamily(EInputBindingSource kind);
        /// 入力源をグリフの ID に変換する。未知のコードでは出力を空にして false を返す。
        static bool BuildGlyphId(const InputPhysicalSource& source, Container::AnsiString& outId);

    private:
        MulticastDelegate<> m_OnBindingsChanged;
        const InputBindingSet* m_Bindings = nullptr;
        const InputGlyphSet* m_Glyphs = nullptr;
    };
}

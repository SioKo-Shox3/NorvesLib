// タイムライン JSON の診断パスを入力中の値の開始行に対応付ける。
#pragma once

#include "Text/JsonDocument.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace Container = Core::Container;

    class TimelineJsonLineMap
    {
    public:
        /// 解析済みのルートとその元のテキストから表を作り直す。UTF-8 は BOM を除いて渡す。
        void Build(const Core::JsonValue& root, const Container::String& text);
        void Build(const Core::JsonValue& root, Container::Span<const uint8_t> text);

        /// パスまたは最も近い祖先の開始行を返す。表が空なら 0 を返す。
        [[nodiscard]] uint32_t FindLine(const Container::String& path) const;

    private:
        // 復号した名前に含まれる NUL も、パスの一文字として保存・比較する。
        Container::Map<Container::VariableArray<TCHAR>, uint32_t> m_Lines;
    };
}

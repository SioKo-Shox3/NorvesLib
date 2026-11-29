// タイムライン JSON の各ノードに入力中の値の開始行を記録する。
#pragma once

#include "Text/JsonDocument.h"

namespace NorvesLib::Modules::Cinematic
{
    namespace Container = Core::Container;

    template<typename Input>
    [[nodiscard]] size_t GetTimelineJsonLineBreakLength(const Input& text, size_t position)
    {
        if (text[position] == '\r')
            return position + 1 < text.size() && text[position + 1] == '\n' ? 2 : 1;
        return text[position] == '\n' ? 1 : 0;
    }

    class TimelineJsonLineMap
    {
    public:
        static constexpr uint32_t InvalidNode = UINT32_MAX;

        /// 解析済みのルートとその元のテキストから表を作り直す。UTF-8 は BOM を除いて渡す。
        void Build(const Core::JsonValue& root, const Container::String& text);
        void Build(const Core::JsonValue& root, Container::Span<const uint8_t> text);

        [[nodiscard]] uint32_t GetRoot() const;
        [[nodiscard]] uint32_t GetChild(uint32_t node, size_t index) const;
        [[nodiscard]] uint32_t GetLine(uint32_t node) const;

        /// パスが指す値または最も近い祖先（オブジェクトか配列）の開始行を返す。表が空なら 0 を返す。
        /// labels・args・targets の写像ではパスの残り全体を一つの名前として照合し、
        /// ほかのオブジェクトでは最初の '.' か '[' までを欄名として照合する。
        [[nodiscard]] uint32_t FindLine(const Core::JsonValue& root, const Container::String& path) const;

    private:
        struct Node
        {
            uint32_t Line = 0;
            uint32_t FirstChild = 0;
            uint32_t ChildCount = 0;
        };

        Container::VariableArray<Node> m_Nodes;
    };
}

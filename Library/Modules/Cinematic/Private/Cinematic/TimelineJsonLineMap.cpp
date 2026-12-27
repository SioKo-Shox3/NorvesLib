// 解析済みの JSON 木と元のテキストを入力順にたどり、診断に使う行番号を記録する。
#include "Cinematic/TimelineJsonLineMap.h"
#include <algorithm>
#include <charconv>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        template<typename Char, typename Nodes>
        struct LineScanner
        {
            Container::Span<const Char> Text;
            Nodes& Result;
            size_t Position = 0;
            uint64_t Line = 1;

            Char Peek() const
            {
                return Position < Text.size() ? Text[Position] : Char{};
            }

            bool Take(char expected)
            {
                if (Peek() != expected)
                    return false;
                ++Position;
                return true;
            }

            void SkipWhitespace()
            {
                while (Position < Text.size())
                {
                    const size_t length = GetTimelineJsonLineBreakLength(Text, Position);
                    if (length != 0)
                    {
                        Position += length;
                        ++Line;
                    }
                    else if (Text[Position] == ' ' || Text[Position] == '\t')
                        ++Position;
                    else
                        return;
                }
            }

            bool SkipString()
            {
                if (!Take('"'))
                    return false;
                while (Position < Text.size())
                {
                    const auto ch = Text[Position++];
                    if (ch == '"')
                        return true;
                    if (static_cast<uint32_t>(ch) < 0x20)
                        return false;
                    if (ch != '\\')
                        continue;

                    switch (Peek())
                    {
                    case '"': case '\\': case '/': case 'b': case 'f': case 'n': case 'r': case 't':
                        ++Position;
                        break;
                    case 'u':
                        ++Position;
                        for (int i = 0; i < 4; ++i)
                        {
                            const auto hex = Peek();
                            if (!((hex >= '0' && hex <= '9') || (hex >= 'a' && hex <= 'f') ||
                                  (hex >= 'A' && hex <= 'F')))
                                return false;
                            ++Position;
                        }
                        break;
                    default: return false;
                    }
                }
                return false;
            }

            bool TakeDigits()
            {
                const size_t start = Position;
                while (Peek() >= '0' && Peek() <= '9')
                    ++Position;
                return Position != start;
            }

            bool SkipNumber()
            {
                Take('-');
                if (!Take('0') && !TakeDigits())
                    return false;
                if (Take('.') && !TakeDigits())
                    return false;
                if (Take('e') || Take('E'))
                {
                    if (!Take('+'))
                        Take('-');
                    return TakeDigits();
                }
                return true;
            }

            bool TakeLiteral(const char* literal)
            {
                for (; *literal; ++literal)
                    if (!Take(*literal))
                        return false;
                return true;
            }

            bool Visit(const Core::JsonValue& value, uint32_t node)
            {
                SkipWhitespace();
                if (!value.IsValid() || Position == Text.size() || Line > UINT32_MAX)
                    return false;
                Result[node].Line = static_cast<uint32_t>(Line);

                switch (value.GetType())
                {
                case Core::JsonType::String:  return SkipString();
                case Core::JsonType::Number:  return SkipNumber();
                case Core::JsonType::Null:    return TakeLiteral("null");
                case Core::JsonType::Boolean: return TakeLiteral(value.AsBool() ? "true" : "false");
                case Core::JsonType::Object:
                case Core::JsonType::Array:   break;
                default: return false;
                }

                const bool object = value.IsObject();
                if (!Take(object ? '{' : '['))
                    return false;
                const size_t count = object ? value.GetObjectSize() : value.GetArraySize();
                if (count > TimelineJsonLineMap::InvalidNode - Result.size())
                    return false;
                // 再帰で子孫を加える前に、直接の子の領域を入力順にまとめて確保する。
                const auto firstChild = static_cast<uint32_t>(Result.size());
                Result[node].FirstChild = firstChild;
                Result[node].ChildCount = static_cast<uint32_t>(count);
                Result.resize(Result.size() + count);
                for (uint32_t i = 0; i < count; ++i)
                {
                    SkipWhitespace();
                    if (i != 0 && !Take(','))
                        return false;
                    if (object)
                    {
                        SkipWhitespace();
                        if (!SkipString())
                            return false;
                        SkipWhitespace();
                        if (!Take(':'))
                            return false;
                    }
                    if (!Visit(object ? value.GetMemberValue(i) : value.GetArrayElement(i), firstChild + i))
                        return false;
                }
                SkipWhitespace();
                return Take(object ? '}' : ']');
            }
        };

        template<typename Char, typename Nodes>
        void BuildLines(const Core::JsonValue& root, Container::Span<const Char> text, Nodes& nodes)
        {
            nodes.clear();
            nodes.emplace_back();
            LineScanner scanner{text, nodes};
            const bool matched = scanner.Visit(root, 0);
            scanner.SkipWhitespace();
            if (!matched || scanner.Position != text.size())
                nodes.clear();
        }

        bool IsNamedMapField(const Container::String& name)
        {
            return name == "labels" || name == "args" || name == "targets";
        }

        struct PathSearch
        {
            const TimelineJsonLineMap& Lines;
            const Container::String& Path;
            uint32_t ClosestNode;
            size_t ClosestDepth = 0;

            bool Visit(const Core::JsonValue& value, uint32_t node, size_t offset, size_t depth, bool isNamedMap = false)
            {
                if (node == TimelineJsonLineMap::InvalidNode)
                    return false;
                if (offset == Path.size() || (depth > ClosestDepth && (value.IsObject() || value.IsArray())))
                {
                    ClosestNode = node;
                    ClosestDepth = depth;
                }
                if (offset == Path.size())
                    return true;

                if (value.IsArray() && Path[offset] == '[')
                {
                    const char* end = Path.data() + Path.size();
                    size_t index;
                    const auto [next, error] = std::from_chars(Path.data() + offset + 1, end, index);
                    if (error != std::errc{} || next == end || *next != ']' || index >= value.GetArraySize() ||
                        (next + 1 != end && next[1] != '.' && next[1] != '['))
                        return false;
                    return Visit(value.GetArrayElement(index), Lines.GetChild(node, index),
                                 next + 1 - Path.data(), depth + 1);
                }
                if (!value.IsObject())
                    return false;
                if (depth != 0)
                {
                    if (Path[offset] != '.')
                        return false;
                    ++offset;
                }

                // 写像では残り全体を名前とし、ほかは最初の区切りまでを欄名とする。同名なら後のメンバーから試す。
                size_t end = Path.size();
                if (!isNamedMap)
                {
                    end = offset;
                    while (end < Path.size() && Path[end] != '.' && Path[end] != '[')
                        ++end;
                }
                for (size_t i = value.GetObjectSize(); i > 0; --i)
                {
                    const auto& name = value.GetMemberName(i - 1);
                    if (name.size() == end - offset && std::equal(name.begin(), name.end(), Path.data() + offset) &&
                        Visit(value.GetMemberValue(i - 1), Lines.GetChild(node, i - 1), end, depth + 1, IsNamedMapField(name)))
                        return true;
                }
                return false;
            }
        };
    }

    void TimelineJsonLineMap::Build(const Core::JsonValue& root, const Container::String& text)
    {
        BuildLines(root, Container::Span<const TCHAR>{text.data(), text.size()}, m_Nodes);
    }

    void TimelineJsonLineMap::Build(const Core::JsonValue& root, Container::Span<const uint8_t> text)
    {
        BuildLines(root, text, m_Nodes);
    }

    uint32_t TimelineJsonLineMap::GetRoot() const
    {
        return m_Nodes.empty() ? InvalidNode : 0;
    }

    uint32_t TimelineJsonLineMap::GetChild(uint32_t node, size_t index) const
    {
        if (node >= m_Nodes.size() || index >= m_Nodes[node].ChildCount)
            return InvalidNode;
        return m_Nodes[node].FirstChild + static_cast<uint32_t>(index);
    }

    uint32_t TimelineJsonLineMap::GetLine(uint32_t node) const
    {
        return node < m_Nodes.size() ? m_Nodes[node].Line : 0;
    }

    uint32_t TimelineJsonLineMap::FindLine(const Core::JsonValue& root, const Container::String& path) const
    {
        PathSearch search{*this, path, GetRoot()};
        search.Visit(root, GetRoot(), 0, 0);
        return GetLine(search.ClosestNode);
    }
}

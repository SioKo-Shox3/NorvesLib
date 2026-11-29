// 解析済みの JSON 木と元のテキストを入力順にたどり、診断に使う行番号を記録する。
#include "Cinematic/TimelineJsonLineMap.h"
#include <cstdio>

namespace NorvesLib::Modules::Cinematic
{
    namespace
    {
        using Path = Container::VariableArray<TCHAR>;
        using Lines = Container::Map<Path, uint32_t>;

        template<typename Char>
        struct LineScanner
        {
            Container::Span<const Char> Text;
            Lines& Result;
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
                for (;; ++Position)
                {
                    switch (Peek())
                    {
                    case '\n': ++Line; break;
                    case ' ': case '\t': case '\r': break;
                    default: return;
                    }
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

            bool Visit(const Core::JsonValue& value, Path& path)
            {
                SkipWhitespace();
                if (!value.IsValid() || Position == Text.size() || Line > UINT32_MAX)
                    return false;
                Result.try_emplace(path, static_cast<uint32_t>(Line));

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
                for (size_t i = 0; i < count; ++i)
                {
                    SkipWhitespace();
                    if (i != 0 && !Take(','))
                        return false;
                    const size_t parentLength = path.size();
                    if (object)
                    {
                        SkipWhitespace();
                        if (!SkipString())
                            return false;
                        SkipWhitespace();
                        if (!Take(':'))
                            return false;

                        // キーの綴りは読み飛ばし、同じ入力順の木から復号済みの名前を得る。
                        const auto& name = value.GetMemberName(i);
                        if (!path.empty())
                            path.push_back('.');
                        path.insert(path.end(), name.begin(), name.end());
                    }
                    else
                    {
                        char suffix[32];
                        const int length = std::snprintf(suffix, sizeof(suffix), "[%zu]", i);
                        path.insert(path.end(), suffix, suffix + length);
                    }
                    if (!Visit(object ? value.GetMemberValue(i) : value.GetArrayElement(i), path))
                        return false;
                    path.resize(parentLength);
                }
                SkipWhitespace();
                return Take(object ? '}' : ']');
            }
        };

        template<typename Char>
        void BuildLines(const Core::JsonValue& root, Container::Span<const Char> text, Lines& lines)
        {
            lines.clear();
            LineScanner<Char> scanner{text, lines};
            Path path;
            const bool matched = scanner.Visit(root, path);
            scanner.SkipWhitespace();
            if (!matched || scanner.Position != text.size())
                lines.clear();
        }
    }

    void TimelineJsonLineMap::Build(const Core::JsonValue& root, const Container::String& text)
    {
        BuildLines(root, Container::Span<const TCHAR>{text.data(), text.size()}, m_Lines);
    }

    void TimelineJsonLineMap::Build(const Core::JsonValue& root, Container::Span<const uint8_t> text)
    {
        BuildLines(root, text, m_Lines);
    }

    uint32_t TimelineJsonLineMap::FindLine(const Container::String& path) const
    {
        Path candidate(path.begin(), path.end());
        for (;;)
        {
            const auto found = m_Lines.find(candidate);
            if (found != m_Lines.end())
                return found->second;
            if (candidate.empty())
                return 0;

            const auto separator = candidate.back() == ']' ? '[' : '.';
            while (!candidate.empty() && candidate.back() != separator)
                candidate.pop_back();
            if (!candidate.empty())
                candidate.pop_back();
        }
    }
}

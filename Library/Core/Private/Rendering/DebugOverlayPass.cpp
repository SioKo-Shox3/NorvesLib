// 名前つきテクスチャのデバッグ表示: 選択の解析・名前の照合・名前の一覧の板の実装
//
// 起動引数 --debug-overlay= の値の解析（純関数）と、RenderThread が書いた名前の一覧を GameThread が読む板を置く。
// 統計が有効な構成（NORVES_ENABLE_STATS。Debug・RelWithDebInfo）だけに存在し、Release の Core には入らない。

#include "Rendering/DebugOverlay.h"

#if NORVES_ENABLE_STATS

#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool IsBlank(char character)
        {
            return character == ' ' || character == '\t' || character == '\r' || character == '\n';
        }

        void SetError(Container::String* outError, const char* message)
        {
            if (outError)
            {
                *outError = message;
            }
        }

        // 後ろに余りの無い有限の小数を読む（数字・符号・小数点・指数の文字だけを許す。空白・inf・nan・16 進は不正）
        bool TryParseFiniteFloat(const Container::String& text, float& outValue)
        {
            if (text.empty())
            {
                return false;
            }
            for (size_t i = 0; i < text.size(); ++i)
            {
                const char character = text[i];
                const bool bAllowed = (character >= '0' && character <= '9') || character == '+' || character == '-' ||
                                      character == '.' || character == 'e' || character == 'E';
                if (!bAllowed)
                {
                    return false;
                }
            }
            char* end = nullptr;
            const double value = std::strtod(text.c_str(), &end);
            if (end != text.c_str() + text.size())
            {
                return false;
            }
            if (!std::isfinite(value) || std::fabs(value) > static_cast<double>(std::numeric_limits<float>::max()))
            {
                return false;
            }
            outValue = static_cast<float>(value);
            return true;
        }
    } // namespace

    const char* DebugOverlayModeToString(DebugOverlayMode mode)
    {
        switch (mode)
        {
        case DebugOverlayMode::Rgb:
            return "rgb";
        case DebugOverlayMode::Heat:
            return "heat";
        case DebugOverlayMode::Vector:
            return "vector";
        }
        return "rgb";
    }

    bool ParseDebugOverlaySpec(const Container::String& spec,
                               DebugOverlaySelection& outSelection,
                               Container::String* outError)
    {
        // 「:」で最大 3 つ（名前・形・範囲）に分ける
        Container::String parts[3];
        size_t partCount = 0;
        size_t start = 0;
        for (;;)
        {
            const size_t colon = spec.find(':', start);
            const size_t end = colon == Container::String::npos ? spec.size() : colon;
            if (partCount == 3)
            {
                SetError(outError, "区切りの「:」が多すぎる（<名前>[:rgb|heat|vector][:最小,最大] の形にする）");
                return false;
            }
            parts[partCount++] = spec.substr(start, end - start);
            if (colon == Container::String::npos)
            {
                break;
            }
            start = colon + 1;
        }

        DebugOverlaySelection selection;

        const Container::String& name = parts[0];
        if (name.empty())
        {
            SetError(outError, "名前が空（描画のグラフに公開されたテクスチャの名前を書く）");
            return false;
        }
        for (size_t i = 0; i < name.size(); ++i)
        {
            if (IsBlank(name[i]))
            {
                SetError(outError, "名前に空白を含めない");
                return false;
            }
        }
        selection.Name = name;

        if (partCount >= 2)
        {
            const Container::String& mode = parts[1];
            if (mode == "rgb")
            {
                selection.Mode = DebugOverlayMode::Rgb;
            }
            else if (mode == "heat")
            {
                selection.Mode = DebugOverlayMode::Heat;
            }
            else if (mode == "vector")
            {
                selection.Mode = DebugOverlayMode::Vector;
            }
            else
            {
                SetError(outError, "形は rgb・heat・vector のどれか（小文字）");
                return false;
            }
        }

        if (partCount == 3)
        {
            const Container::String& range = parts[2];
            const size_t comma = range.find(',');
            if (comma == Container::String::npos || range.find(',', comma + 1) != Container::String::npos)
            {
                SetError(outError, "範囲は「最小,最大」の形（カンマ 1 つ）にする");
                return false;
            }
            float rangeMin = 0.0f;
            float rangeMax = 0.0f;
            if (!TryParseFiniteFloat(range.substr(0, comma), rangeMin) ||
                !TryParseFiniteFloat(range.substr(comma + 1), rangeMax))
            {
                SetError(outError, "範囲の最小・最大は有限の小数にする");
                return false;
            }
            if (!(rangeMin < rangeMax))
            {
                SetError(outError, "範囲は最小 < 最大にする");
                return false;
            }
            selection.RangeMin = rangeMin;
            selection.RangeMax = rangeMax;
        }

        outSelection = std::move(selection);
        return true;
    }

    bool DebugOverlayNameMatches(Container::StringView graphName, Container::StringView selectedName)
    {
        if (selectedName.size() == 0)
        {
            return false;
        }

        // 「.」を除いて比べる（完全一致はもちろん、"GBufferVelocity" と "GBuffer.Velocity" も同じとみなす）
        size_t graphIndex = 0;
        size_t selectedIndex = 0;
        for (;;)
        {
            while (graphIndex < graphName.size() && graphName[graphIndex] == '.')
            {
                ++graphIndex;
            }
            while (selectedIndex < selectedName.size() && selectedName[selectedIndex] == '.')
            {
                ++selectedIndex;
            }
            const bool bGraphEnd = graphIndex >= graphName.size();
            const bool bSelectedEnd = selectedIndex >= selectedName.size();
            if (bGraphEnd || bSelectedEnd)
            {
                return bGraphEnd && bSelectedEnd;
            }
            if (graphName[graphIndex] != selectedName[selectedIndex])
            {
                return false;
            }
            ++graphIndex;
            ++selectedIndex;
        }
    }

    void DebugOverlayTextureNameBoard::Publish(Container::VariableArray<Container::String>&& names, uint64_t frameNumber)
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Names = std::move(names);
        m_FrameNumber = frameNumber;
    }

    uint64_t DebugOverlayTextureNameBoard::CopyTo(Container::VariableArray<Container::String>& outNames) const
    {
        Thread::ScopedLock lock(m_Mutex);
        outNames = m_Names;
        return m_FrameNumber;
    }

} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS

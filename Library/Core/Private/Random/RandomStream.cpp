#include "Random/RandomStream.h"

#include <cmath>

namespace NorvesLib::Random
{
    namespace
    {
        constexpr unsigned HexWordLength = 16;
        constexpr TCHAR HexDigits[] = TEXT("0123456789abcdef");

        bool ParseHexWord(const Core::Container::String& text, unsigned offset, uint64_t& word)
        {
            uint64_t value = 0;
            for (unsigned i = 0; i < HexWordLength; ++i)
            {
                const TCHAR digit = text[offset + i];
                uint64_t nibble;
                if (digit >= TEXT('0') && digit <= TEXT('9'))
                {
                    nibble = uint64_t(digit - TEXT('0'));
                }
                else if (digit >= TEXT('a') && digit <= TEXT('f'))
                {
                    nibble = uint64_t(digit - TEXT('a')) + 10u;
                }
                else if (digit >= TEXT('A') && digit <= TEXT('F'))
                {
                    nibble = uint64_t(digit - TEXT('A')) + 10u;
                }
                else
                {
                    return false;
                }
                value = (value << 4u) | nibble;
            }
            word = value;
            return true;
        }
    }

    RandomStream::RandomStream()
    {
        Seed(0, 0);
    }

    RandomStream::RandomStream(uint64_t seed, uint64_t streamId)
    {
        Seed(seed, streamId);
    }

    void RandomStream::Seed(uint64_t seed, uint64_t streamId)
    {
        m_State.State = 0;
        m_State.Increment = (streamId << 1u) | 1u;
        NextU32();
        m_State.State += seed;
        NextU32();
    }

    float RandomStream::NextFloatRange(float minValue, float maxValue)
    {
        const double t = double(NextFloat01());
        if (minValue == maxValue)
        {
            return minValue;
        }

        const float value = float(double(minValue) + (double(maxValue) - double(minValue)) * t);
        if (value == maxValue)
        {
            return std::nextafter(maxValue, minValue);
        }
        return value;
    }

    RandomStreamState RandomStream::Save() const
    {
        return m_State;
    }

    void RandomStream::Restore(const RandomStreamState& state)
    {
        m_State = state;
    }

    Core::Container::String RandomStream::SaveToHexString() const
    {
        TCHAR text[HexWordLength * 2u + 1u]{};
        for (unsigned i = 0; i < HexWordLength; ++i)
        {
            const unsigned shift = (HexWordLength - 1u - i) * 4u;
            text[i] = HexDigits[(m_State.State >> shift) & 0xFu];
            text[HexWordLength + i] = HexDigits[(m_State.Increment >> shift) & 0xFu];
        }
        return Core::Container::String(text);
    }

    bool RandomStream::RestoreFromHexString(const Core::Container::String& text)
    {
        if (text.length() != HexWordLength * 2u)
        {
            return false;
        }

        RandomStreamState state;
        if (!ParseHexWord(text, 0, state.State) ||
            !ParseHexWord(text, HexWordLength, state.Increment) ||
            (state.Increment & 1u) == 0u)
        {
            return false;
        }

        Restore(state);
        return true;
    }
} // namespace NorvesLib::Random

#pragma once

#include "Container/String.h"

#include <cstdint>
#include <type_traits>

namespace NorvesLib::Random
{
    // PCG32 の状態。バイト列として保存・復元できる。
    struct RandomStreamState
    {
        uint64_t State = 0;
        uint64_t Increment = 0; // 初期化済みのストリームでは奇数。
    };
    static_assert(std::is_trivially_copyable_v<RandomStreamState>);

    class RandomStream
    {
    public:
        RandomStream();
        RandomStream(uint64_t seed, uint64_t streamId);
        void Seed(uint64_t seed, uint64_t streamId);

        uint32_t NextU32()
        {
            const uint64_t old = m_State.State;
            m_State.State = old * 6364136223846793005ULL + m_State.Increment;
            const uint32_t xorshifted = uint32_t(((old >> 18u) ^ old) >> 27u);
            const uint32_t rot = uint32_t(old >> 59u);
            return (xorshifted >> rot) | (xorshifted << ((0u - rot) & 31u));
        }

        // [0, 1) の乱数を返す。
        float NextFloat01()
        {
            return float(NextU32() >> 8u) * (1.0f / 16777216.0f);
        }

        // [0, bound) の偏りのない乱数を返す。bound が 0 のときは状態を進めず 0 を返す。
        uint32_t NextUIntBelow(uint32_t bound)
        {
            if (bound == 0)
            {
                return 0;
            }

            uint64_t m = uint64_t(NextU32()) * bound;
            uint32_t l = uint32_t(m);
            if (l < bound)
            {
                const uint32_t t = (0u - bound) % bound;
                while (l < t)
                {
                    m = uint64_t(NextU32()) * bound;
                    l = uint32_t(m);
                }
            }
            return uint32_t(m >> 32u);
        }

        // minValue < maxValue なら [minValue, maxValue)、等しければ minValue、
        // minValue > maxValue なら (maxValue, minValue] の値を返す。
        // どの場合も乱数の状態をちょうど 1 回進める。
        float NextFloatRange(float minValue, float maxValue);

        RandomStreamState Save() const;

        // Save で取得した状態を復元する。
        void Restore(const RandomStreamState& state);

        // State と Increment をこの順に各 16 桁の小文字の 16 進数で返す。
        Core::Container::String SaveToHexString() const;

        // 大文字・小文字を問わず 32 桁の 16 進数を読み取る。形式が不正か Increment が偶数なら状態を保持する。
        bool RestoreFromHexString(const Core::Container::String& text);

    private:
        RandomStreamState m_State;
    };
    static_assert(std::is_trivially_copyable_v<RandomStream>);
} // namespace NorvesLib::Random

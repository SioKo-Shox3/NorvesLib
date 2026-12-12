#pragma once

#include "Random/RandomStream.h"
#include "Thread/Thread.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Random
{
    enum class ERandomStreamId : uint8_t
    {
        Gameplay = 0,
        AI = 1,
        Cosmetic = 2,
        Audio = 3,
        Count = 4
    };

    enum class ERandomSeedSource : uint8_t
    {
        Default,
        Argument,
        Clock
    };

    class RandomStreamRegistry
    {
    public:
        // MasterSeed 0 から派生させる。持ち主のスレッドは Initialize で決める。
        RandomStreamRegistry();

        // GameThread で呼び、全ストリームを派生し直して呼び出し元を持ち主にする。
        void Initialize(uint64_t masterSeed, ERandomSeedSource source);
        uint64_t GetMasterSeed() const noexcept;
        ERandomSeedSource GetSeedSource() const noexcept;

        // 範囲外の ID は nullptr を返す。開発ビルドでは初期化前と持ち主以外からの取得も拒否する。
        RandomStream* GetStream(ERandomStreamId id);

        // 同じ MasterSeed に対し、ID ごとに異なる種を返す。
        static uint64_t DeriveStreamSeed(uint64_t masterSeed, ERandomStreamId id) noexcept;
        static uint64_t MakeClockSeed() noexcept;

    private:
        void SeedStreams();

        RandomStream m_Streams[static_cast<size_t>(ERandomStreamId::Count)];
        uint64_t m_MasterSeed = 0;
        ERandomSeedSource m_Source = ERandomSeedSource::Default;
        NorvesLib::Thread::Thread::ThreadId m_OwnerThreadId{};
        bool m_bOwnerBound = false;
    };
} // namespace NorvesLib::Random

#include "Random/RandomStreamRegistry.h"
#include "Debug/DebugConfig.h"
#include "Logging/LogMacros.h"

#include <chrono>

namespace
{
    constexpr uint64_t Mix64(uint64_t value) noexcept
    {
        value += 0x9E3779B97F4A7C15ull;
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return value ^ (value >> 31);
    }
}

namespace NorvesLib::Random
{
    RandomStreamRegistry::RandomStreamRegistry()
    {
        SeedStreams();
    }

    void RandomStreamRegistry::Initialize(uint64_t masterSeed, ERandomSeedSource source)
    {
        m_MasterSeed = masterSeed;
        m_Source = source;
        SeedStreams();
        m_OwnerThreadId = NorvesLib::Thread::Thread::GetCurrentThreadId();
        m_bOwnerBound = true;
    }

    uint64_t RandomStreamRegistry::GetMasterSeed() const noexcept
    {
        return m_MasterSeed;
    }

    ERandomSeedSource RandomStreamRegistry::GetSeedSource() const noexcept
    {
        return m_Source;
    }

    RandomStream* RandomStreamRegistry::GetStream(ERandomStreamId id)
    {
        const auto index = static_cast<unsigned int>(id);
        if (index >= static_cast<unsigned int>(ERandomStreamId::Count))
        {
            return nullptr;
        }

#if NORVES_BUILD_DEVELOPMENT
        if (!m_bOwnerBound)
        {
            NORVES_LOG_ERROR("Random", "RANDOM_STREAM_NOT_INITIALIZED id=%u 乱数ストリームの登録簿が初期化されていません", index);
            return nullptr;
        }
        if (m_OwnerThreadId != NorvesLib::Thread::Thread::GetCurrentThreadId())
        {
            NORVES_LOG_ERROR("Random", "RANDOM_STREAM_WRONG_THREAD id=%u 乱数ストリームは持ち主のスレッドから取得してください", index);
            return nullptr;
        }
#endif

        return &m_Streams[index];
    }

    uint64_t RandomStreamRegistry::DeriveStreamSeed(uint64_t masterSeed, ERandomStreamId id) noexcept
    {
        return Mix64(masterSeed ^ Mix64(static_cast<uint64_t>(id) + 1u));
    }

    uint64_t RandomStreamRegistry::MakeClockSeed() noexcept
    {
        const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        return Mix64(static_cast<uint64_t>(nanoseconds));
    }

    void RandomStreamRegistry::SeedStreams()
    {
        for (size_t index = 0; index < static_cast<size_t>(ERandomStreamId::Count); ++index)
        {
            const auto id = static_cast<ERandomStreamId>(index);
            m_Streams[index].Seed(DeriveStreamSeed(m_MasterSeed, id), static_cast<uint64_t>(index));
        }
    }
} // namespace NorvesLib::Random

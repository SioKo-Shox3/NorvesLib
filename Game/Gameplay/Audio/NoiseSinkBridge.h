// 音の出来事を AI の知覚へ渡す読み手と、騒音が残る時間を定義する。
#pragma once

#include "Audio/AudioNoiseEvents.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Modules::AI
{
    class INoiseSink;
}

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;

    struct NoiseSinkBridgeSettings
    {
        float LifetimeSeconds = static_cast<float>(AudioModule::AudioNoiseQueue::kTimeToLiveSeconds);
    };

    struct NoiseSinkBridgeDiagnostics
    {
        uint64_t SubmittedCount = 0; ///< AI が受け取った件数。
        uint64_t DroppedCount = 0; ///< 読み出したうち、無音などで送らなかった件数と AI が拒んだ件数の合計。
    };

    /// GameThread 専用。列、騒音の受け口、エンジンは破棄まで借用する。
    class NoiseSinkBridge final
    {
    public:
        NoiseSinkBridge(const AudioModule::AudioNoiseQueue& queue, NorvesLib::Modules::AI::INoiseSink& sink,
                        const NorvesLib::Core::Engine::Engine& engine, NoiseSinkBridgeSettings settings = {});
        NoiseSinkBridge(const NoiseSinkBridge&) = delete;
        NoiseSinkBridge& operator=(const NoiseSinkBridge&) = delete;

        /// 作成後に積まれた未失効の出来事を古い順に読み、拒否されたものも再送しない。
        void Tick();
        [[nodiscard]] const NoiseSinkBridgeDiagnostics& GetDiagnostics() const { return m_Diagnostics; }

    private:
        const AudioModule::AudioNoiseQueue& m_Queue;
        NorvesLib::Modules::AI::INoiseSink& m_Sink;
        const NorvesLib::Core::Engine::Engine& m_Engine;
        NoiseSinkBridgeSettings m_Settings;
        AudioModule::AudioNoiseCursor m_Cursor;
        NoiseSinkBridgeDiagnostics m_Diagnostics;
    };
} // 名前空間 Game::Gameplay::Audio

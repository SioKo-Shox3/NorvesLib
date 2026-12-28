#include "Audio/XAudio2BackendFactory.h"

#include "Audio/AudioDomain.h"
#include "Container/VariableArray.h"
#include "Logging/LogMacros.h"
#include "Math/MathTypes.h"
#include "Thread/Atomic.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <Windows.h>
#include <mmdeviceapi.h>
#include <xaudio2.h>
#include <xaudio2fx.h>

namespace NorvesLib::Modules::Audio::Private
{
    namespace
    {
        static_assert(kAudioMaxVoicePcmBytes <= XAUDIO2_MAX_BUFFER_BYTES,
                      "共通の PCM バイト数の上限は XAudio2 の単一バッファの上限以下にしてください");

        class XAudio2Backend;

        class XAudio2VoiceCallback final : public IXAudio2VoiceCallback
        {
        public:
            XAudio2VoiceCallback(XAudio2Backend& owner,
                                 VoiceHandle handle,
                                 AudioBackendEventMailbox& mailbox,
                                 bool bStreaming)
                : m_Owner(owner), m_Handle(handle), m_Mailbox(mailbox), m_bStreaming(bStreaming)
            {
            }

            void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) override {}
            void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() override {}
            void STDMETHODCALLTYPE OnStreamEnd() override;
            void STDMETHODCALLTYPE OnBufferStart(void*) override {}
            void STDMETHODCALLTYPE OnBufferEnd(void*) override;
            void STDMETHODCALLTYPE OnLoopEnd(void*) override {}
            void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT) override;

        private:
            XAudio2Backend& m_Owner;
            VoiceHandle m_Handle;
            AudioBackendEventMailbox& m_Mailbox;
            bool m_bStreaming;
        };

        class XAudio2EngineCallback final : public IXAudio2EngineCallback
        {
        public:
            explicit XAudio2EngineCallback(XAudio2Backend& owner) : m_Owner(owner) {}

            void STDMETHODCALLTYPE OnProcessingPassStart() override {}
            void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
            void STDMETHODCALLTYPE OnCriticalError(HRESULT) override;

        private:
            XAudio2Backend& m_Owner;
        };

        /**
         * @brief MMDevice の通知スレッドから既定の出力装置の変更を知らせる。
         * コールバック内ではロック、メモリ確保、ログ出力、通知の登録解除を行わない。
         */
        class XAudio2DeviceNotificationClient final : public IMMNotificationClient
        {
        public:
            explicit XAudio2DeviceNotificationClient(XAudio2Backend& owner) : m_Owner(owner) {}

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override
            {
                if (object == nullptr)
                {
                    return E_POINTER;
                }
                if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient))
                {
                    *object = static_cast<IMMNotificationClient*>(this);
                    AddRef();
                    return S_OK;
                }
                *object = nullptr;
                return E_NOINTERFACE;
            }

            // バックエンドがメンバとして所有するため、参照数が 0 になっても破棄しない。
            ULONG STDMETHODCALLTYPE AddRef() override { return ++m_RefCount; }
            ULONG STDMETHODCALLTYPE Release() override { return --m_RefCount; }

            HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override;
            HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

        private:
            XAudio2Backend& m_Owner;
            Thread::Atomic<ULONG> m_RefCount{1};
        };

        constexpr uint32_t kBusChannelCount = 2;

        struct XAudio2BusRecord
        {
            IXAudio2SubmixVoice* Voice = nullptr;
            AudioBusId Parent = AudioBusId::Master;
            uint32_t Depth = 0;
            float Volume = 1.0f;
        };

        struct XAudio2VoiceRecord
        {
            uint32_t Generation = 0;
            uint32_t InputChannelCount = 0;
            uint32_t DestinationChannelCount = 0;
            IXAudio2SourceVoice* Voice = nullptr;
            IXAudio2Voice* BusDestination = nullptr;
            AudioBusId OutputBus = AudioBusId::Master;
            float ReverbSendGain = 0.0f;
            float ReverbLeftGain = 1.0f;
            float ReverbRightGain = 1.0f;
            Core::Container::TUniquePtr<XAudio2VoiceCallback> Callback;
            bool bStreaming = false;
            bool bEndOfStreamSubmitted = false;
            Core::Container::VariableArray<uint8_t> ChunkSlots;
            uint32_t ChunkSlotBytes = 0;
            uint32_t NextChunkSlot = 0;
        };

        class XAudio2Backend final : public IAudioBackend
        {
        public:
            ~XAudio2Backend() override
            {
                Shutdown();
            }

            AudioResult Initialize(IAudioBackendEventSink& eventSink, uint64_t shutdownEpoch) override
            {
                if (m_Engine != nullptr)
                {
                    return AudioResult::AlreadyInState;
                }
                // XAudio2 の初期化に失敗しても、次の装置変更で再試行できるように登録を残す。
                m_EventSink.Store(&eventSink);
                m_ShutdownEpoch.Store(shutdownEpoch);
                m_bAcceptingDeviceEvents.Store(true);
                RegisterDeviceNotifications(/*bLogFailure=*/true);

                IXAudio2* engine = nullptr;
                if (FAILED(XAudio2Create(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR)))
                {
                    return AudioResult::BackendFailure;
                }
                if (FAILED(engine->RegisterForCallbacks(&m_EngineCallback)))
                {
                    engine->Release();
                    return AudioResult::BackendFailure;
                }
                IXAudio2MasteringVoice* masteringVoice = nullptr;
                if (FAILED(engine->CreateMasteringVoice(&masteringVoice)))
                {
                    engine->UnregisterForCallbacks(&m_EngineCallback);
                    engine->Release();
                    return AudioResult::BackendFailure;
                }
                XAUDIO2_VOICE_DETAILS voiceDetails{};
                masteringVoice->GetVoiceDetails(&voiceDetails);
                m_OutputChannelCount = voiceDetails.InputChannels;
                m_OutputSampleRate = voiceDetails.InputSampleRate;
                m_bAcceptingCallbacks.Store(true);
                m_Engine = engine;
                m_MasteringVoice = masteringVoice;
                return AudioResult::Success;
            }

            [[nodiscard]] bool IsDeviceChangeNotificationActive() const override
            {
                return m_DeviceEnumerator != nullptr;
            }

            bool RetryDeviceChangeNotification() override
            {
                if (m_EventSink.Load() == nullptr)
                {
                    return false;
                }
                if (IsDeviceChangeNotificationActive())
                {
                    return true;
                }

                RegisterDeviceNotifications(/*bLogFailure=*/false);
                if (!IsDeviceChangeNotificationActive())
                {
                    return false;
                }
                LOG_INFO("AUDIO_DEVICE notify=restored 既定の音の出力の装置の変更を再び追えるようになりました。");
                return true;
            }

            AudioResult CreateBus(AudioBusId bus, AudioBusId parent) override
            {
                const uint32_t index = static_cast<uint32_t>(bus);
                const uint32_t parentIndex = static_cast<uint32_t>(parent);
                if (m_Engine == nullptr || index >= kAudioBusCount ||
                    (bus != AudioBusId::Master && parentIndex >= kAudioBusCount))
                {
                    return AudioResult::BackendFailure;
                }
                XAudio2BusRecord& record = m_Buses[index];
                if (record.Voice != nullptr)
                {
                    return AudioResult::AlreadyInState;
                }

                IXAudio2Voice* destination = m_MasteringVoice;
                uint32_t depth = 0;
                if (bus != AudioBusId::Master)
                {
                    const XAudio2BusRecord& parentRecord = m_Buses[parentIndex];
                    if (parentRecord.Voice == nullptr)
                    {
                        return AudioResult::BackendFailure;
                    }
                    destination = parentRecord.Voice;
                    depth = parentRecord.Depth + 1;
                }

                XAUDIO2_SEND_DESCRIPTOR send{0, destination};
                const XAUDIO2_VOICE_SENDS sends{1, &send};
                IXAudio2SubmixVoice* voice = nullptr;
                // 送り元の子が親より先に処理されるよう、深いバスほど小さい段を割り当てる。
                if (FAILED(m_Engine->CreateSubmixVoice(&voice, kBusChannelCount, 48000, 0, kAudioBusCount - depth, &sends)))
                {
                    return AudioResult::BackendFailure;
                }
                record = {voice, bus == AudioBusId::Master ? AudioBusId::Master : parent, depth};
                if (bus == AudioBusId::Master)
                {
                    CreateReverbSubmix(voice);
                }
                return AudioResult::Success;
            }

            AudioResult SetReverbParameters(const AudioReverbPreset& params) override
            {
                if (m_ReverbVoice == nullptr || !std::isfinite(params.WetDryMix) ||
                    !std::isfinite(params.Room) || !std::isfinite(params.RoomHF) ||
                    !std::isfinite(params.RoomRolloffFactor) || !std::isfinite(params.DecayTime) ||
                    !std::isfinite(params.DecayHFRatio) || !std::isfinite(params.Reflections) ||
                    !std::isfinite(params.ReflectionsDelay) || !std::isfinite(params.Reverb) ||
                    !std::isfinite(params.ReverbDelay) || !std::isfinite(params.Diffusion) ||
                    !std::isfinite(params.Density) || !std::isfinite(params.HFReference))
                {
                    return AudioResult::BackendFailure;
                }

                const auto millibels = [](float value, float upper) -> INT32
                {
                    return static_cast<INT32>(std::lround(std::clamp(value, -10000.0f, upper)));
                };
                XAUDIO2FX_REVERB_I3DL2_PARAMETERS i3dl2{};
                i3dl2.WetDryMix = std::clamp(params.WetDryMix, 0.0f, 100.0f);
                i3dl2.Room = millibels(params.Room, 0.0f);
                i3dl2.RoomHF = millibels(params.RoomHF, 0.0f);
                i3dl2.RoomRolloffFactor = std::clamp(params.RoomRolloffFactor, 0.0f, 10.0f);
                i3dl2.DecayTime = std::clamp(params.DecayTime, 0.1f, 20.0f);
                i3dl2.DecayHFRatio = std::clamp(params.DecayHFRatio, 0.1f, 2.0f);
                i3dl2.Reflections = millibels(params.Reflections, 1000.0f);
                i3dl2.ReflectionsDelay = std::clamp(params.ReflectionsDelay, 0.0f, 0.3f);
                i3dl2.Reverb = millibels(params.Reverb, 2000.0f);
                i3dl2.ReverbDelay = std::clamp(params.ReverbDelay, 0.0f, 0.1f);
                i3dl2.Diffusion = std::clamp(params.Diffusion, 0.0f, 100.0f);
                i3dl2.Density = std::clamp(params.Density, 0.0f, 100.0f);
                i3dl2.HFReference = std::clamp(params.HFReference, 20.0f, 20000.0f);

                XAUDIO2FX_REVERB_PARAMETERS native{};
#if _WIN32_WINNT >= _WIN32_WINNT_WIN10
                ReverbConvertI3DL2ToNative(&i3dl2, &native, FALSE);
#else
                ReverbConvertI3DL2ToNative(&i3dl2, &native);
#endif
                return SUCCEEDED(m_ReverbVoice->SetEffectParameters(0, &native, sizeof(native)))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetBusVolume(AudioBusId bus, float gain) override
            {
                const uint32_t index = static_cast<uint32_t>(bus);
                if (index >= kAudioBusCount || !std::isfinite(gain) || gain < 0.0f || m_Buses[index].Voice == nullptr)
                {
                    return AudioResult::BackendFailure;
                }
                if (FAILED(m_Buses[index].Voice->SetVolume(gain)))
                {
                    return AudioResult::BackendFailure;
                }
                m_Buses[index].Volume = gain;
                AudioResult result = AudioResult::Success;
                if (bus != AudioBusId::Master)
                {
                    for (const XAudio2VoiceRecord& record : m_Voices)
                    {
                        if (record.Voice != nullptr && FAILED(ApplyReverbSend(record, bus)))
                        {
                            result = AudioResult::BackendFailure;
                        }
                    }
                }
                return result;
            }

            using IAudioBackend::CreateVoice;
            AudioResult CreateVoice(VoiceHandle handle,
                                    const AudioBackendVoiceDesc& desc,
                                    AudioBackendEventMailbox& mailbox) override
            {
                const AudioPcmFormat& format = desc.Format;
                const uint32_t busIndex = static_cast<uint32_t>(desc.OutputBus);
                if (m_Engine == nullptr || !format.IsSupported() || !handle.IsValid() || busIndex >= kAudioBusCount ||
                    !std::isfinite(desc.MaxFrequencyRatio) || desc.MaxFrequencyRatio < XAUDIO2_MIN_FREQ_RATIO ||
                    desc.MaxFrequencyRatio > XAUDIO2_MAX_FREQ_RATIO || !std::isfinite(desc.ReverbSendGain) ||
                    desc.ReverbSendGain < 0.0f || desc.ReverbSendGain > 1.0f)
                {
                    return AudioResult::BackendFailure;
                }
                if (handle.Index >= m_Voices.size())
                {
                    m_Voices.resize(static_cast<size_t>(handle.Index) + 1);
                }
                XAudio2VoiceRecord& record = m_Voices[handle.Index];
                if (record.Voice != nullptr)
                {
                    return AudioResult::BackendFailure;
                }

                auto callback = Core::Container::MakeUnique<XAudio2VoiceCallback>(*this, handle, mailbox, desc.bStreaming);
                if (desc.bStreaming)
                {
                    record.ChunkSlotBytes = kAudioStreamChunkFrames * format.BlockAlignment;
                    record.ChunkSlots.resize(kAudioStreamQueueDepth * record.ChunkSlotBytes);
                }
                WAVEFORMATEX waveFormat{};
                waveFormat.wFormatTag = WAVE_FORMAT_PCM;
                waveFormat.nChannels = format.ChannelCount;
                waveFormat.nSamplesPerSec = format.SampleRate;
                waveFormat.wBitsPerSample = format.BitsPerSample;
                waveFormat.nBlockAlign = format.BlockAlignment;
                waveFormat.nAvgBytesPerSec = format.SampleRate * format.BlockAlignment;
                AudioBusId outputBus = desc.OutputBus;
                IXAudio2SubmixVoice* destination = m_Buses[busIndex].Voice;
                if (destination == nullptr)
                {
                    outputBus = AudioBusId::Master;
                    destination = m_Buses[static_cast<uint32_t>(outputBus)].Voice;
                }
                const bool hasReverbSend = desc.ReverbSendGain > 0.0f && m_ReverbVoice != nullptr && destination != nullptr;
                XAUDIO2_SEND_DESCRIPTOR outputs[]{{0, destination}, {0, m_ReverbVoice}};
                const XAUDIO2_VOICE_SENDS sends{hasReverbSend ? 2u : 1u, outputs};
                IXAudio2SourceVoice* voice = nullptr;
                if (FAILED(m_Engine->CreateSourceVoice(&voice, &waveFormat, XAUDIO2_VOICE_USEFILTER, desc.MaxFrequencyRatio,
                                                       callback.get(), destination != nullptr ? &sends : nullptr)))
                {
                    record = {};
                    return AudioResult::BackendFailure;
                }
                record.bStreaming = desc.bStreaming;
                record.bEndOfStreamSubmitted = false;
                record.BusDestination = destination;
                record.OutputBus = outputBus;
                record.ReverbSendGain = hasReverbSend ? desc.ReverbSendGain : 0.0f;
                record.ReverbLeftGain = format.ChannelCount == 1 ? 0.70710678f : 1.0f;
                record.ReverbRightGain = record.ReverbLeftGain;
                record.Generation = handle.Generation;
                record.InputChannelCount = format.ChannelCount;
                record.DestinationChannelCount = destination != nullptr ? kBusChannelCount : m_OutputChannelCount;
                record.Voice = voice;
                record.Callback = std::move(callback);
                if (FAILED(ApplyReverbSend(record)))
                {
                    voice->DestroyVoice();
                    record = {};
                    return AudioResult::BackendFailure;
                }
                return AudioResult::Success;
            }

            AudioResult SubmitVoice(VoiceHandle handle,
                                    Core::Container::Span<const uint8_t> pcmBytes,
                                    const AudioBufferDesc& bufferDesc) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr || record->bStreaming || pcmBytes.empty() || pcmBytes.size() > XAUDIO2_MAX_BUFFER_BYTES)
                {
                    return AudioResult::BackendFailure;
                }
                const uint32_t blockAlignment = record->InputChannelCount * sizeof(int16_t);
                if (pcmBytes.size() % blockAlignment != 0)
                {
                    return AudioResult::BackendFailure;
                }
                const uint32_t totalFrames = static_cast<uint32_t>(pcmBytes.size() / blockAlignment);
                if (bufferDesc.StartFrame >= totalFrames)
                {
                    return AudioResult::BackendFailure;
                }
                uint32_t loopLength = 0;
                if (bufferDesc.bLoop)
                {
                    if (bufferDesc.LoopBeginFrame >= totalFrames)
                    {
                        return AudioResult::BackendFailure;
                    }
                    const uint32_t remainingFrames = totalFrames - bufferDesc.LoopBeginFrame;
                    loopLength = bufferDesc.LoopLengthFrames == 0 ? remainingFrames : bufferDesc.LoopLengthFrames;
                    // 減算後の範囲で調べ、加算のオーバーフローを防ぐ。ループ開始は再生開始より前でもよい。
                    if (loopLength > remainingFrames ||
                        bufferDesc.LoopBeginFrame + loopLength <= bufferDesc.StartFrame)
                    {
                        return AudioResult::BackendFailure;
                    }
                }
                XAUDIO2_BUFFER buffer{};
                buffer.Flags = XAUDIO2_END_OF_STREAM;
                buffer.AudioBytes = static_cast<UINT32>(pcmBytes.size());
                buffer.pAudioData = pcmBytes.data();
                buffer.PlayBegin = bufferDesc.StartFrame;
                // 長さ0は開始位置も0の場合だけ有効なので、途中開始時は末尾までの長さを明示する。
                buffer.PlayLength = bufferDesc.StartFrame == 0 ? 0 : totalFrames - bufferDesc.StartFrame;
                if (bufferDesc.bLoop)
                {
                    buffer.LoopCount = XAUDIO2_LOOP_INFINITE;
                    buffer.LoopBegin = bufferDesc.LoopBeginFrame;
                    // クリップ全体のループは、末尾ちょうどの明示長を避けて文書化された長さ0で指定する。
                    buffer.LoopLength = bufferDesc.LoopBeginFrame == 0 && loopLength == totalFrames ? 0 : loopLength;
                }
                if (FAILED(record->Voice->SubmitSourceBuffer(&buffer)))
                {
                    return AudioResult::BackendFailure;
                }
                record->bEndOfStreamSubmitted = true;
                return AudioResult::Success;
            }

            AudioResult SubmitVoiceChunk(VoiceHandle handle, Core::Container::Span<const uint8_t> pcmBytes,
                                         bool bEndOfStream) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr || !record->bStreaming || pcmBytes.empty() || pcmBytes.size() > record->ChunkSlotBytes ||
                    pcmBytes.size() % (record->InputChannelCount * sizeof(int16_t)) != 0)
                {
                    return AudioResult::BackendFailure;
                }
                XAUDIO2_VOICE_STATE state{};
                record->Voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
                if (state.BuffersQueued >= kAudioStreamQueueDepth)
                {
                    return AudioResult::BackendFailure;
                }
                // 再生中もキューに含まれ、提出順に消費される。空きがあれば次の環状スロットはもう参照されていない。
                uint8_t* slot = record->ChunkSlots.data() + record->NextChunkSlot * record->ChunkSlotBytes;
                std::memcpy(slot, pcmBytes.data(), pcmBytes.size());
                XAUDIO2_BUFFER buffer{};
                buffer.Flags = bEndOfStream ? XAUDIO2_END_OF_STREAM : 0;
                buffer.AudioBytes = static_cast<UINT32>(pcmBytes.size());
                buffer.pAudioData = slot;
                if (FAILED(record->Voice->SubmitSourceBuffer(&buffer)))
                {
                    return AudioResult::BackendFailure;
                }
                if (bEndOfStream)
                {
                    record->bEndOfStreamSubmitted = true;
                }
                record->NextChunkSlot = (record->NextChunkSlot + 1) % kAudioStreamQueueDepth;
                return AudioResult::Success;
            }

            AudioResult GetVoiceQueuedBufferCount(VoiceHandle handle, uint32_t& outCount) override
            {
                const XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    outCount = 0;
                    return AudioResult::BackendFailure;
                }
                XAUDIO2_VOICE_STATE state{};
                record->Voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
                outCount = state.BuffersQueued;
                return AudioResult::Success;
            }

            AudioResult GetVoicePlayedSamples(VoiceHandle handle, uint64_t& outSamples) override
            {
                outSamples = 0;
                const XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::BackendFailure;
                }
                XAUDIO2_VOICE_STATE state{};
                record->Voice->GetState(&state, 0);
                // 終端の再生後は SamplesPlayed が 0 に戻る。途中でキューが空になっただけなら累計は有効。
                if (record->bEndOfStreamSubmitted && state.BuffersQueued == 0)
                {
                    return AudioResult::BackendFailure;
                }
                outSamples = state.SamplesPlayed;
                return AudioResult::Success;
            }

            AudioResult SetVoiceVolume(VoiceHandle handle, float volume) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                return record != nullptr && SUCCEEDED(record->Voice->SetVolume(volume))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetVoiceFilter(VoiceHandle handle, float lowpassCutoffHz, float oneOverQ) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr || !std::isfinite(lowpassCutoffHz) || !std::isfinite(oneOverQ))
                {
                    return AudioResult::BackendFailure;
                }

                // ソースのフィルタはサンプルレート変換後に動くため、送り先のマスタリングボイスの入力レートを使う。
                const float fs = m_OutputSampleRate > 0 ? static_cast<float>(m_OutputSampleRate) : 48000.0f;
                // 2 sin(π f/fs) は fs/6 で上限の 1 に達する。それ以上は 1/Q = 1 のとき素通し相当とし、
                // fs/2 を超えて正弦が下がる領域に入らないよう、変換前に遮断周波数を丸める。
                const float cutoff = std::clamp(lowpassCutoffHz, 0.0f, fs / 6.0f);
                const float frequency = std::clamp(2.0f * std::sin(Math::Constants::PI * cutoff / fs),
                                                   0.0f, XAUDIO2_MAX_FILTER_FREQUENCY);
                const XAUDIO2_FILTER_PARAMETERS params{LowPassFilter, frequency,
                                                       std::clamp(oneOverQ, 1.0e-3f, XAUDIO2_MAX_FILTER_ONEOVERQ)};
                return SUCCEEDED(record->Voice->SetFilterParameters(&params, XAUDIO2_COMMIT_NOW))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetVoiceFrequencyRatio(VoiceHandle handle, float ratio) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                return record != nullptr && SUCCEEDED(record->Voice->SetFrequencyRatio(ratio))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult SetVoiceOutputGains(VoiceHandle handle, float leftGain, float rightGain) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr || record->InputChannelCount < 1 || record->InputChannelCount > 2 ||
                    record->DestinationChannelCount < 1 || record->DestinationChannelCount > XAUDIO2_MAX_AUDIO_CHANNELS)
                {
                    return AudioResult::BackendFailure;
                }
                const uint32_t sourceChannels = record->InputChannelCount;
                float levels[2 * XAUDIO2_MAX_AUDIO_CHANNELS]{};
                // 行列は入力チャンネル数 × 出力番号 + 入力番号の順に並べる。
                if (record->DestinationChannelCount == 1)
                {
                    const float monoGain = (leftGain + rightGain) * 0.5f;
                    for (uint32_t source = 0; source < sourceChannels; ++source)
                    {
                        levels[source] = monoGain;
                    }
                }
                else
                {
                    levels[0] = leftGain;
                    levels[sourceChannels + (sourceChannels == 1 ? 0 : 1)] = rightGain;
                }
                if (FAILED(record->Voice->SetOutputMatrix(record->BusDestination, sourceChannels, record->DestinationChannelCount, levels)))
                {
                    return AudioResult::BackendFailure;
                }
                record->ReverbLeftGain = leftGain;
                record->ReverbRightGain = rightGain;
                return SUCCEEDED(ApplyReverbSend(*record)) ? AudioResult::Success : AudioResult::BackendFailure;
            }

            AudioResult PauseVoice(VoiceHandle handle) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                return record != nullptr && SUCCEEDED(record->Voice->Stop(XAUDIO2_PLAY_TAILS))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult ResumeVoice(VoiceHandle handle) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                return record != nullptr && SUCCEEDED(record->Voice->Start(0))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioResult StartVoice(VoiceHandle handle) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                return record != nullptr && SUCCEEDED(record->Voice->Start(0))
                    ? AudioResult::Success
                    : AudioResult::BackendFailure;
            }

            AudioBackendStopResult StopVoice(VoiceHandle handle) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return {AudioResult::BackendFailure, false, false};
                }
                if (FAILED(record->Voice->Stop(0)))
                {
                    return {AudioResult::BackendFailure, false, false};
                }
                if (FAILED(record->Voice->FlushSourceBuffers()))
                {
                    return {AudioResult::BackendFailure, true, false};
                }
                return {AudioResult::Success, true, true};
            }

            void QuiesceCallbacks() override
            {
                m_bAcceptingCallbacks.Store(false);
                m_bAcceptingDeviceEvents.Store(false);
                m_EventSink.Exchange(nullptr);
                if (m_Engine != nullptr)
                {
                    m_Engine->StopEngine();
                }
                for (XAudio2VoiceRecord& record : m_Voices)
                {
                    if (record.Voice != nullptr)
                    {
                        record.Voice->Stop(0);
                        record.Voice->FlushSourceBuffers();
                    }
                }
                WaitForCallbacks();
            }

            AudioResult DestroyVoice(VoiceHandle handle) override
            {
                XAudio2VoiceRecord* record = Resolve(handle);
                if (record == nullptr)
                {
                    return AudioResult::BackendFailure;
                }
                record->Voice->DestroyVoice();
                *record = {};
                return AudioResult::Success;
            }

            void Shutdown() override
            {
                m_bAcceptingCallbacks.Store(false);
                m_bAcceptingDeviceEvents.Store(false);
                m_EventSink.Exchange(nullptr);
                UnregisterDeviceNotifications();
                WaitForCallbacks();
                for (XAudio2VoiceRecord& record : m_Voices)
                {
                    if (record.Voice != nullptr)
                    {
                        record.Voice->DestroyVoice();
                        record = {};
                    }
                }
                if (m_ReverbVoice != nullptr)
                {
                    m_ReverbVoice->DestroyVoice();
                    m_ReverbVoice = nullptr;
                }
                // 子から親へ破棄し、送り先を参照するボイスが残らないようにする。
                for (uint32_t depth = kAudioBusCount; depth > 0; --depth)
                {
                    for (XAudio2BusRecord& bus : m_Buses)
                    {
                        if (bus.Voice != nullptr && bus.Depth == depth - 1)
                        {
                            bus.Voice->DestroyVoice();
                            bus = {};
                        }
                    }
                }
                if (m_MasteringVoice != nullptr)
                {
                    m_MasteringVoice->DestroyVoice();
                    m_MasteringVoice = nullptr;
                }
                if (m_Engine != nullptr)
                {
                    m_Engine->UnregisterForCallbacks(&m_EngineCallback);
                    m_Engine->Release();
                    m_Engine = nullptr;
                }
                if (m_XAudio2Module != nullptr)
                {
                    FreeLibrary(m_XAudio2Module);
                    m_XAudio2Module = nullptr;
                }
                m_OutputChannelCount = 0;
                m_OutputSampleRate = 0;
                m_ShutdownEpoch.Store(0);
            }

            void Emit(AudioBackendEventMailbox& mailbox,
                      VoiceHandle handle,
                      AudioBackendEventKind kind) noexcept
            {
                ++m_InFlightCallbacks;
                if (!m_bAcceptingCallbacks.Load())
                {
                    --m_InFlightCallbacks;
                    return;
                }
                IAudioBackendEventSink* sink = m_EventSink.Load();
                if (sink != nullptr)
                {
                    sink->EnqueueBackendEvent(mailbox, handle, m_ShutdownEpoch.Load(), kind);
                }
                --m_InFlightCallbacks;
            }

            void EmitDeviceLost() noexcept
            {
                ++m_InFlightCallbacks;
                if (!m_bAcceptingDeviceEvents.Load())
                {
                    --m_InFlightCallbacks;
                    return;
                }
                IAudioBackendEventSink* sink = m_EventSink.Load();
                if (sink != nullptr)
                {
                    sink->OnBackendDeviceLost(m_ShutdownEpoch.Load());
                }
                --m_InFlightCallbacks;
            }

        private:
            void WaitForCallbacks()
            {
                while (m_InFlightCallbacks.Load() != 0)
                {
                    ::Sleep(0);
                }
            }

            void RegisterDeviceNotifications(bool bLogFailure)
            {
                if (m_DeviceEnumerator != nullptr)
                {
                    return;
                }

                // GameThread で初期化した分だけ、同じスレッドで COM を解除する。
                HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                m_bComInitialized = (hr == S_OK || hr == S_FALSE);
                if (m_bComInitialized || hr == RPC_E_CHANGED_MODE)
                {
                    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          IID_PPV_ARGS(&m_DeviceEnumerator));
                    if (SUCCEEDED(hr))
                    {
                        hr = m_DeviceEnumerator->RegisterEndpointNotificationCallback(&m_DeviceClient);
                        if (SUCCEEDED(hr))
                        {
                            return;
                        }
                        m_DeviceEnumerator->Release();
                        m_DeviceEnumerator = nullptr;
                    }
                }
                UnregisterDeviceNotifications();
                if (bLogFailure)
                {
                    LOG_WARNING("AUDIO_DEVICE notify=unavailable hr=0x%08x 既定の音の出力の装置の変更を追えません。",
                                static_cast<unsigned int>(hr));
                }
            }

            void UnregisterDeviceNotifications()
            {
                if (m_DeviceEnumerator != nullptr)
                {
                    m_DeviceEnumerator->UnregisterEndpointNotificationCallback(&m_DeviceClient);
                    m_DeviceEnumerator->Release();
                    m_DeviceEnumerator = nullptr;
                }
                if (m_bComInitialized)
                {
                    CoUninitialize();
                    m_bComInitialized = false;
                }
            }

            void CreateReverbSubmix(IXAudio2SubmixVoice* masterBus)
            {
                // エンジンと同じ DLL から、その版のパラメータ構造体を受け取る効果を作る。
                m_XAudio2Module = LoadLibraryEx(XAUDIO2_DLL, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (m_XAudio2Module == nullptr)
                {
                    return;
                }
                using CreateReverbFn = HRESULT (__stdcall*)(IUnknown**);
                const auto createReverb = reinterpret_cast<CreateReverbFn>(GetProcAddress(m_XAudio2Module, "CreateAudioReverb"));
                IUnknown* reverb = nullptr;
                if (createReverb == nullptr || FAILED(createReverb(&reverb)))
                {
                    return;
                }

                XAUDIO2_EFFECT_DESCRIPTOR effect{reverb, TRUE, kBusChannelCount};
                const XAUDIO2_EFFECT_CHAIN chain{1, &effect};
                XAUDIO2_SEND_DESCRIPTOR send{0, masterBus};
                const XAUDIO2_VOICE_SENDS sends{1, &send};
                IXAudio2SubmixVoice* voice = nullptr;
                if (SUCCEEDED(m_Engine->CreateSubmixVoice(&voice, kBusChannelCount, 48000, 0, kAudioBusCount - 1, &sends, &chain)))
                {
                    m_ReverbVoice = voice;
                }
                reverb->Release();
            }

            float GetReverbPathGain(AudioBusId bus, AudioBusId changedBus, bool& needsUpdate) const
            {
                // Master は全経路に共通し、その音量はリバーブの出力先で掛かる。
                needsUpdate = changedBus == AudioBusId::Master;
                float gain = 1.0f;
                for (uint32_t i = 0; i < kAudioBusCount && bus != AudioBusId::Master; ++i)
                {
                    const uint32_t index = static_cast<uint32_t>(bus);
                    if (index >= kAudioBusCount)
                    {
                        break;
                    }
                    needsUpdate = needsUpdate || bus == changedBus;
                    gain *= m_Buses[index].Volume;
                    bus = m_Buses[index].Parent;
                }
                return gain;
            }

            HRESULT ApplyReverbSend(const XAudio2VoiceRecord& record, AudioBusId changedBus = AudioBusId::Master)
            {
                if (record.ReverbSendGain == 0.0f)
                {
                    return S_OK;
                }
                bool needsUpdate;
                const float pathGain = GetReverbPathGain(record.OutputBus, changedBus, needsUpdate);
                if (!needsUpdate)
                {
                    return S_OK;
                }
                return SetReverbOutputMatrix(record.Voice, record.InputChannelCount,
                                             record.ReverbLeftGain * record.ReverbSendGain * pathGain,
                                             record.ReverbRightGain * record.ReverbSendGain * pathGain);
            }

            HRESULT SetReverbOutputMatrix(IXAudio2SourceVoice* voice, uint32_t sourceChannels, float leftGain, float rightGain)
            {
                float levels[2 * kBusChannelCount]{};
                levels[0] = leftGain;
                levels[sourceChannels * kBusChannelCount - 1] = rightGain;
                return voice->SetOutputMatrix(m_ReverbVoice, sourceChannels, kBusChannelCount, levels);
            }

            XAudio2VoiceRecord* Resolve(VoiceHandle handle)
            {
                if (!handle.IsValid() || handle.Index >= m_Voices.size())
                {
                    return nullptr;
                }
                XAudio2VoiceRecord& record = m_Voices[handle.Index];
                return record.Generation == handle.Generation && record.Voice != nullptr ? &record : nullptr;
            }

            XAudio2BusRecord m_Buses[kAudioBusCount]{};
            XAudio2EngineCallback m_EngineCallback{*this};
            XAudio2DeviceNotificationClient m_DeviceClient{*this};
            IMMDeviceEnumerator* m_DeviceEnumerator = nullptr;
            bool m_bComInitialized = false;
            IXAudio2* m_Engine = nullptr;
            IXAudio2MasteringVoice* m_MasteringVoice = nullptr;
            IXAudio2SubmixVoice* m_ReverbVoice = nullptr;
            HMODULE m_XAudio2Module = nullptr;
            uint32_t m_OutputChannelCount = 0;
            uint32_t m_OutputSampleRate = 0;
            Thread::Atomic<IAudioBackendEventSink*> m_EventSink{nullptr};
            Thread::Atomic<uint64_t> m_ShutdownEpoch{0};
            Thread::Atomic<bool> m_bAcceptingCallbacks{false};
            Thread::Atomic<bool> m_bAcceptingDeviceEvents{false};
            Thread::Atomic<uint32_t> m_InFlightCallbacks{0};
            Core::Container::VariableArray<XAudio2VoiceRecord> m_Voices;
        };

        void STDMETHODCALLTYPE XAudio2EngineCallback::OnCriticalError(HRESULT)
        {
            m_Owner.EmitDeviceLost();
        }

        HRESULT STDMETHODCALLTYPE XAudio2DeviceNotificationClient::OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR)
        {
            // 既定の装置がなくなり、装置 ID が渡されない場合も知らせる。
            if (flow == eRender && role == eConsole)
            {
                m_Owner.EmitDeviceLost();
            }
            return S_OK;
        }

        void XAudio2VoiceCallback::OnStreamEnd()
        {
            m_Owner.Emit(m_Mailbox, m_Handle, AudioBackendEventKind::Drained);
        }

        void XAudio2VoiceCallback::OnBufferEnd(void*)
        {
            if (!m_bStreaming)
            {
                m_Owner.Emit(m_Mailbox, m_Handle, AudioBackendEventKind::Drained);
            }
        }

        void XAudio2VoiceCallback::OnVoiceError(void*, HRESULT)
        {
            m_Owner.Emit(m_Mailbox, m_Handle, AudioBackendEventKind::VoiceError);
        }
    } // namespace

    Core::Container::TUniquePtr<IAudioBackend> CreatePlatformAudioBackend()
    {
        return Core::Container::MakeUnique<XAudio2Backend>();
    }
} // namespace NorvesLib::Modules::Audio::Private

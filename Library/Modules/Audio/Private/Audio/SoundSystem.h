#pragma once

#include "Audio/AudioNoiseEvents.h"
#include "Audio/IAudioOcclusion.h"
#include "Audio/ISoundSystem.h"
#include "Audio/SoundBank.h"
#include "Asset/AssetBlob.h"
#include "Container/UnorderedMap.h"
#include "Debug/DebugConfig.h"
#include "Random/Random.h"

#if NORVES_BUILD_DEBUG
#include "Thread/Thread.h"
#endif

namespace NorvesLib::Modules::Audio::Private
{
    class AudioMixerDomain;

    enum class SoundPauseScope : uint8_t
    {
        None,
        World,
        All
    };

    struct SoundSystemConfig
    {
        uint32_t MaxConcurrentVoices = 32;
    };

    class SoundSystem final : public ISoundSystem
    {
        friend class SoundSystemTestAccess;

    public:
        SoundSystem(IAudioService& service, Random::Generator generator, const SoundSystemConfig& config = {});
        SoundSystem(const SoundSystem&) = delete;
        SoundSystem& operator=(const SoundSystem&) = delete;

        void SetPauseScope(SoundPauseScope scope);
        void BindMixer(AudioMixerDomain* mixer);
        /**
         * 音の出力を作り直した後にモジュールが呼ぶ。GameThread 専用。
         * 物理ボイスを持つループ再生のうち、停止要求のないものを休眠させる。
         * 次の Update で仮想の再生位置からボイスを作り直す。ループしない再生は Update が Drained を見て終了する。
         */
        void OnBackendDeviceLost();
        void Update(float deltaSeconds);
        /** モジュールが Update の前に渡すリスナー状態。非有限の成分があれば前の状態を保つ。 */
        void SetListener(const AudioListenerState& listener);
        /** 遮蔽モードが Evaluator の 3D の声を追跡する更新器を借用する。nullptr で外す。寿命はモジュールが持つ。 */
        void SetAudioOcclusion(IAudioOcclusion* occlusion);
        /** モジュールが所有する音の出来事の列を借用する。nullptr で外す。 */
        void SetNoiseQueue(AudioNoiseQueue* queue);
        AudioResult Shutdown();
        AudioResult RegisterDefinition(SoundDefinition definition);
        /** 登録済みの定義を引く。無ければ nullptr。GameThread 専用。 */
        [[nodiscard]] const SoundDefinition* FindDefinition(SoundId id) const override;
        /** 登録済みの定義の集合が変わるたびに増える版。足音が候補を作り直す時期を知るのに使う。GameThread 専用。 */
        [[nodiscard]] uint64_t GetDefinitionVersion() const;
        AudioResult UnregisterDefinition(SoundId id);
        AudioResult LoadBank(const Core::Asset::AssetSystem& assets,
                             Core::Container::AnsiStringView bankLogicalPath, SoundBankLoadReport& outReport) override;
        AudioResult UnloadBank(Core::Container::AnsiStringView bankLogicalPath) override;
        AudioResult PlayGlobal(SoundId id, const SoundPlayParams& params, SoundInstanceHandle& outHandle) override;
        AudioResult PlayAt(SoundId id, const Math::Vector3& position, const SoundPlayParams& params, SoundInstanceHandle& outHandle) override;
        /**
         * SetInstanceAudible(handle, false) と同じ休眠要求を立て、物理ボイスを作らずに 2D 再生を始める。
         * ボイスの送り先には outputBus を使い、バンクの bus とクリップのカテゴリより優先する。
         * 休眠からの復帰時も同じ送り先でボイスを作り直す。outputBus が Master か範囲外なら InvalidState を返す。
         * 仮想の再生位置は 0 から進み、SetInstanceAudible(handle, true) の後の Update でその位置から復帰する。
         * Update ごとに求めた音量（音源のフェードイン・停止のフェード・3D での背後減衰を含む）が物理ボイスに最後に適用した値と
         * 少しでも違えば、差が kAudioSpatialParameterEpsilon 以下でも送り、送れなければ次の Update で送り直す。
         * 定義・音量・フェード・同時発音の受付の検査は PlayGlobal と同じ。GameThread 専用。
         */
        AudioResult PlayGlobalDormant(SoundId id, AudioBusId outputBus, const SoundPlayParams& params, SoundInstanceHandle& outHandle);
        /**
         * PlayAt の休眠で始める版。3D の音源設定の検査とステレオの拒否は PlayAt と同じ。GameThread 専用。
         * ボイスの送り先には outputBus を使い、バンクの bus とクリップのカテゴリより優先する。
         * 休眠からの復帰時も同じ送り先でボイスを作り直す。outputBus が Master か範囲外なら InvalidState を返す。
         * Update ごとに求めた音量（音源のフェードイン・停止のフェード・3D での背後減衰を含む）が物理ボイスに最後に適用した値と
         * 少しでも違えば、差が kAudioSpatialParameterEpsilon 以下でも送り、送れなければ次の Update で送り直す。
         */
        AudioResult PlayAtDormant(SoundId id, const Math::Vector3& position, AudioBusId outputBus,
                                  const SoundPlayParams& params, SoundInstanceHandle& outHandle);
        /**
         * 定義の clipIndex 番目のクリップを指定して位置で鳴らす。足音の袋など、呼び出し側が実クリップを選ぶときに使う。
         * 3D でリスナーからの距離が MaxDistance × 1.05 を超え、開始時点で休眠になる場合は、インスタンスを作らず Rejected を返す。
         * この場合、乱数の状態と、クールダウン・重複抑止・クリップ選択の記録は変わらない。
         * clipIndex が範囲外なら PlayAt と同じく定義の中から選ぶ。GameThread 専用。
         */
        AudioResult PlayAtClip(SoundId id, uint32_t clipIndex, const Math::Vector3& position,
                               const SoundPlayParams& params, SoundInstanceHandle& outHandle);
        AudioResult Stop(SoundInstanceHandle handle, const SoundFade& fade) override;
        AudioResult StopOwner(uint64_t ownerKey, const SoundFade& fade) override;
        AudioResult ReleaseOwner(uint64_t ownerKey, const SoundFade& fade) override;
        AudioResult SetVolume(SoundInstanceHandle handle, float volume) override;
        AudioResult SetPitch(SoundInstanceHandle handle, float semitones) override;
        /**
         * 環境音のミキサーが決めた音量を再生に正確に反映する。検査と戻り値は SetVolume と同じ。GameThread 専用。
         * 3D でも物理ボイスに最後に適用した音量と少しでも違えば送り、kAudioSpatialParameterEpsilon 以下の差も省かない。
         * 休眠中は値だけを保存し、ボイスを作り直すときに使う。
         */
        AudioResult SetVolumeExact(SoundInstanceHandle handle, float volume);
        /**
         * ピッチを設定する。検査と戻り値は SetPitch と同じ。GameThread 専用。
         * 3D でも物理ボイスに最後に適用した周波数比と少しでも違えば送る。
         */
        AudioResult SetPitchExact(SoundInstanceHandle handle, float semitones);
        AudioResult SetEmitterPosition(SoundInstanceHandle handle, const Math::Vector3& position) override;
        AudioResult SetInstanceAudible(SoundInstanceHandle handle, bool bAudible) override;
        /**
         * 休眠中のループの仮想再生位置を、ループ区間の始め + phase01 × 区間長に置き直す。GameThread 専用。
         * 負の位相は区間の始めに、1 以上の位相は終端の直前に丸める。
         * @return 古いハンドルは StaleHandle。停止要求後・非ループ・休眠中以外・空の区間・非有限の位相は InvalidState。設定できれば Success。
         */
        AudioResult SetInstanceResumePhase(SoundInstanceHandle handle, float phase01);
        [[nodiscard]] bool IsPlaying(SoundInstanceHandle handle) const override;
        [[nodiscard]] bool IsAudible(SoundInstanceHandle handle) const override;
        void SetMasterVolume(float volume) override;
        [[nodiscard]] float GetMasterVolume() const override;
        void SetCategoryVolume(SoundCategory category, float volume) override;
        [[nodiscard]] float GetCategoryVolume(SoundCategory category) const override;
        [[nodiscard]] SoundSystemDiagnostics GetDiagnostics() const override;
        void GetSpatialVoices(Core::Container::VariableArray<AudioSpatialVoiceRecord>& outVoices) const override;

    private:
        struct Instance
        {
            uint32_t Generation = 1;
            bool bActive = false;
            bool bStopRequested = false;
            bool bPausedByScope = false; ///< ポーズ範囲の変更で止めた物理ボイスだけを再開する。
            bool bStopVoiceIssued = false;
            bool bVirtual = false; ///< 物理ボイスを手放して休眠している。
            bool bVirtualByDistance = false; ///< 距離による休眠条件が成立している。
            bool bVirtualRequested = false; ///< 呼び出し側が休眠を求めている。
            bool bExactVolume = false; ///< 休眠を指定して始めた再生では、Update でも音量が LastVoiceVolume と少しでも違えば送る。
            bool bGlobal = true;
            bool bLoop = false;
            VoiceHandle Voice;
            SoundClip Clip; ///< ボイスの再作成に使う、選択済みのクリップ。
            Core::Asset::AssetBlob PcmBlob; ///< 休眠からボイスを作り直せるよう、開始時の PCM を共有する。
            Core::Asset::CookedAudioData StreamAudio; ///< 開始時のヘッダ情報を控え、圧縮した音声を共有する。
            AudioPcmFormat Format; ///< 再生位置の更新とボイスの再作成に使う開始時の形式。
            uint64_t FrameCount = 0; ///< 再生区間の終端を求めるために控えた開始時のフレーム数。
            AudioVoiceDesc VoiceDesc; ///< 作成時のループ区間とピッチ上限を保持し、開始フレームは作成のたびに指定する。
            double PlayFrame = 0.0; ///< 仮想時計で進めるクリップ内の再生位置（フレーム）。
            SoundId DefinitionId;
            Core::Identity DuckTag;
            SoundPlayParams Params;
            uint64_t OwnerKey = 0;
            double AgeSeconds = 0.0;
            uint64_t PlaySequence = 0;
            uint8_t Priority = 128;
            Core::Scene::ESoundClass SoundClass = Core::Scene::ESoundClass::Ambient; ///< 遮蔽の評価で使う分類。
            Math::Vector3 Position;
            bool bSpatial = false; ///< 3D 音源として再生するか。
            AudioEmitterSpatialSettings SpatialSettings; ///< この音源の距離減衰とドップラーの設定。
            Math::Vector3 PendingPosition; ///< 次の更新に使う最新の位置。
            bool bHasPendingPosition = false; ///< 未反映の位置があるか。
            Math::Vector3 Velocity; ///< 直近の更新で求めた音源速度。
            float SpatialVolumeScale = 1.0f; ///< 音量に掛ける背後減衰。
            float RearHighFrequencyFactor = 1.0f; ///< 背後から届く音の高域係数。
            float DopplerRatio = 1.0f; ///< ピッチに掛けるドップラー比。
            float LastLeftGain = 0.0f; ///< 最後に送信に成功した左の利得。
            float LastRightGain = 0.0f; ///< 最後に送信に成功した右の利得。
            float MaxFrequencyRatio = 2.0f; ///< 3D ボイスの作成時に設定した周波数比の上限。
            float LastFrequencyRatio = 0.0f; ///< 最後に送信に成功した周波数比。
            SoundCategory Category = SoundCategory::Effect;
            uint32_t FadeOutMs = 0;
            float BaseGain = 1.0f;
            float Gain = 1.0f;
            float FadeStartGain = 1.0f;
            float FadeSeconds = 0.0f;
            double FadeElapsedSeconds = 0.0;
            SoundFadeCurve FadeCurve = SoundFadeCurve::Linear;
            float LastVoiceVolume = 0.0f;

            /** 再生区間の終端（含まない）を返す。クリップが空なら 0 を返す。 */
            [[nodiscard]] uint64_t GetPlaybackEndFrame() const;
            [[nodiscard]] bool UsesOcclusionEvaluator() const
            {
                return bSpatial && SpatialSettings.OcclusionMode == AudioOcclusionMode::Evaluator;
            }
            /** 現在位置での係数を求め、音量とピッチの変更にも使う値を保持する。 */
            AudioSpatialResult ComputeSpatial(const AudioListenerState& listener);
        };

        struct RecentPlay
        {
            double TimeSeconds = 0.0;
            uint64_t Frame = 0;
            Math::Vector3 Position;
            bool bGlobal = true;
        };

        struct DefinitionState
        {
            static constexpr uint32_t RecentPlayCapacity = 8;
            RecentPlay RecentPlays[RecentPlayCapacity];
            uint32_t RecentPlayCount = 0;
            uint32_t NextRecentPlay = 0;
            uint32_t LastClipIndex = UINT32_MAX;
            double LastPlayedSeconds = 0.0;
            bool bHasPlayed = false;
        };

        [[nodiscard]] bool IsOwnerThread() const;
        AudioResult LoadBankFromText(Core::Container::AnsiStringView bankKey,
                                     Core::Container::Span<const uint8_t> jsonBytes,
                                     const SoundBankClipResolver& resolveClip, SoundBankLoadReport& outReport);
        AudioResult Play(SoundId id, const Math::Vector3& position, bool bGlobal,
                         const SoundPlayParams& params, SoundInstanceHandle& outHandle, uint32_t forcedClipIndex = UINT32_MAX,
                         bool bRequirePhysicalVoice = false, bool bStartDormant = false, const AudioBusId* outputBusOverride = nullptr);
        void PushNoiseEvent(const SoundDefinition& definition, const Math::Vector3& position, bool bGlobal,
                            const SoundPlayParams& params);
        /**
         * 指定フレームからボイスを開始する。休眠からの復帰時も再開フレームを渡して作り直す。
         * ストリームの場合はサービスがデコーダを再開位置まで進める。
         */
        AudioResult StartInstanceVoice(Instance& instance, uint64_t startFrame);
        AudioResult ApplyWorldVoicePause(Instance& instance);
        void TrackVoiceIfSpatial(const Instance& instance);
        void UntrackVoice(const Instance& instance);
        void VirtualizeInstance(Instance& instance);
        void TryDevirtualizeInstance(Instance& instance);
        [[nodiscard]] uint32_t GetPhysicalVoiceCount() const;
        [[nodiscard]] float GetInstanceFrequencyRatio(const Instance& instance) const;
        bool AdvancePlayFrame(Instance& instance, float deltaSeconds) const;
        [[nodiscard]] uint64_t GetResumeFrame(const Instance& instance) const;
        // 上限と抑制の方針は、この入口に集約する。
        AudioResult CheckPlayAdmission(const SoundDefinition& definition, Instance& candidate,
                                       uint32_t forcedClipIndex, uint32_t& outStealIndex, uint32_t& outClipIndex);
        [[nodiscard]] static bool IsLowerVoiceRank(const Instance& left, const Instance& right);
        AudioResult StealInstance(uint32_t index);
        void RecordPlay(SoundId id, const Math::Vector3& position, bool bGlobal, uint32_t clipIndex);
        uint32_t SelectClipIndex(uint32_t count, uint32_t forcedClipIndex, uint32_t lastClipIndex);
        uint32_t AcquireSlot();
        void ReleaseSlot(uint32_t index);
        Instance* Resolve(SoundInstanceHandle handle);
        const Instance* Resolve(SoundInstanceHandle handle) const;
        float ResolveFadeSeconds(const SoundFade& fade, uint32_t defaultMs, bool bStopping);
        void BeginStop(Instance& instance, const SoundFade& fade);
        [[nodiscard]] float GetVoiceVolume(const Instance& instance) const;
        AudioResult SetVolumeImpl(SoundInstanceHandle handle, float volume, bool bExact);
        AudioResult SetPitchImpl(SoundInstanceHandle handle, float semitones, bool bExact);
        /** bExact が真なら 3D でも ε で更新を省かず、LastVoiceVolume と違えば送る。 */
        AudioResult ApplyVolume(Instance& instance, bool bExact = false);
        /** 音源の移動を反映し、左右の利得と周波数比の変化をボイスに送る。 */
        void UpdateSpatial(Instance& instance, float deltaSeconds);

        IAudioService& m_Service;
        AudioMixerDomain* m_Mixer = nullptr;
        IAudioOcclusion* m_Occlusion = nullptr;
        AudioNoiseQueue* m_NoiseQueue = nullptr;
        Random::Generator m_Generator;
        SoundSystemConfig m_Config;
        Core::Container::UnorderedMap<SoundId, SoundDefinition, SoundId::Hasher> m_Definitions;
        uint64_t m_DefinitionVersion = 0;
        Core::Container::UnorderedMap<SoundId, DefinitionState, SoundId::Hasher> m_DefinitionStates;
        Core::Container::VariableArray<Instance> m_Instances;
        Core::Container::UnorderedMap<Core::Identity, Core::Container::VariableArray<SoundId>, Core::Identity::Hasher> m_Banks;
        Core::Container::VariableArray<uint32_t> m_FreeIndices;
        SoundSystemDiagnostics m_Diagnostics;
        AudioListenerState m_Listener; ///< 空間計算に使うリスナーの状態。
        float m_MasterVolume = 1.0f;
        float m_CategoryVolumes[kSoundCategoryCount] = {1.0f, 1.0f};
        double m_TimeSeconds = 0.0;
        uint64_t m_Frame = 0;
        uint64_t m_PlaySequence = 0;
        SoundPauseScope m_PauseScope = SoundPauseScope::None;
        bool m_bShutdown = false;
#if NORVES_BUILD_DEBUG
        Thread::Thread::ThreadId m_OwnerThreadId;
#endif
    };

    class SoundSystemTestAccess
    {
    public:
        // UTF-8 の JSON バイト列から、実際の読み込みと同じ登録経路を通す。
        static AudioResult LoadBankFromText(SoundSystem& system, Core::Container::AnsiStringView bankKey,
                                            Core::Container::Span<const uint8_t> jsonBytes,
                                            const SoundBankClipResolver& resolveClip, SoundBankLoadReport& outReport);
        static bool PrepareInstanceGenerationWrap(SoundSystem& system, SoundInstanceHandle& handle);
        [[nodiscard]] static VoiceHandle GetVoiceHandle(const SoundSystem& system, SoundInstanceHandle handle);
    };
} // namespace NorvesLib::Modules::Audio::Private

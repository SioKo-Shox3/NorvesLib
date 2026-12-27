#pragma once

#include "Audio/AudioBackend.h"
#include "Audio/IAudioModule.h"
#include "Audio/IAudioService.h"
#include "Container/PointerTypes.h"

namespace NorvesLib::Core::Scene
{
    class AcousticTransmissionEvaluator;
}

namespace NorvesLib::Modules::Audio
{
    // 1 voice に渡せる PCM のバイト数の上限。全バックエンドで共通とし、XAudio2 の単一バッファの上限以下に保つ。
    inline constexpr uint64_t kAudioMaxVoicePcmBytes = 0x80000000ull;

    // サービスと SoundSystem が再生前に、1 回に送る PCM のバイト数と再生の指定を検査する。
    [[nodiscard]] bool IsPlayableVoiceDesc(uint64_t frameCount, uint64_t pcmBytes, const AudioVoiceDesc& desc) noexcept;
}

namespace NorvesLib::Modules::Audio::Private
{
    // ストリームは復号した PCM をチャンク単位で送る。
    [[nodiscard]] constexpr uint64_t GetStreamChunkBytes(const AudioPcmFormat& format) noexcept
    {
        return static_cast<uint64_t>(kAudioStreamChunkFrames) * format.BlockAlignment;
    }

    class AudioOcclusionUpdater;

    // モジュールがサービスの遮蔽更新器を借りるための内部の口。
    [[nodiscard]] AudioOcclusionUpdater* GetAudioServiceOcclusion(IAudioService& service);
    // モジュールがサービスの遮蔽更新器に評価器を渡すための内部の口。
    void SetAudioServiceAcousticsEvaluator(IAudioService& service, const Core::Scene::AcousticTransmissionEvaluator* evaluator);
    // モジュールがサービスに 3D の声の記録の持ち主を結び付けるための内部の口。nullptr で外す。
    void SetAudioServiceSpatialVoiceSource(IAudioService& service, const ISoundSystem* source);

    // モジュールがポーズ理由に応じて全ボイスを一時停止・再開するための内部の口。
    // 呼び手の PauseVoice による個別停止は、全体停止を解除しても保持する。
    AudioResult SetAudioServiceSuspended(IAudioService& service, bool bSuspended);

    // 成否を問わずバックエンドの作り直しを試した回数を返す。
    // モジュールはこの数の変化を見てミキサーの状態を戻し、SoundSystem に知らせる。
    [[nodiscard]] uint64_t GetAudioServiceBackendResetCount(const IAudioService& service);

    /// バックエンドの初期化が済み、サービスが音なしでも終了済みでもなければ true を返す。
    [[nodiscard]] bool IsAudioServiceBackendReady(const IAudioService& service);

    /// 作り直しの後にバスと音量を戻せなかったとき、全ての声を Drained 扱いにし、音なしにする。
    /// バックエンドの声を破棄し、以後の CreateVoice などは InvalidState を返す。バックエンドを
    /// 終了せずに装置の通知の登録を残し、次の通知で作り直しを再び試す。既に音を出せない状態なら何もしない。
    void EnterAudioServiceSilentMode(IAudioService& service);

    class AudioServiceTestAccess
    {
    public:
        static bool PrepareVoiceGenerationWrap(IAudioService& service, VoiceHandle& handle);
        [[nodiscard]] static size_t GetVoiceSlotCount(const IAudioService& service);
        [[nodiscard]] static size_t GetMailboxAllocationCount(const IAudioService& service);
    };

    [[nodiscard]] Core::Container::TUniquePtr<IAudioService> CreateAudioServiceForBackend(
        Core::Container::TUniquePtr<IAudioBackend> backend);
    [[nodiscard]] Core::Container::TUniquePtr<IAudioModule> CreateAudioModuleForBackend(
        Core::Container::TUniquePtr<IAudioBackend> backend, const AudioModuleOptions& options = {});
} // namespace NorvesLib::Modules::Audio::Private

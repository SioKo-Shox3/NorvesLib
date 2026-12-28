#pragma once

#include "Audio/AudioReverb.h"
#include "Audio/AudioTypes.h"
#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::Audio
{
    class AudioClipResource;
    class AudioStreamResource;
    struct AudioSpatialVoiceRecord;

    /**
     * @brief Backend-neutral audio service driven on the GameThread.
     */
    class IAudioService
    {
    public:
        virtual ~IAudioService() = default;

        virtual AudioResult Initialize() = 0;
        virtual AudioResult CreateVoice(const Core::Container::TSharedPtr<AudioClipResource>& clip,
                                        VoiceHandle& outHandle) = 0;
        /** @brief Submitted のボイスを Playing にする。全体または個別の一時停止中は、両方の停止理由が外れるまで再生開始を待つ。 */
        virtual AudioResult StartVoice(VoiceHandle handle) = 0;
        virtual AudioResult StopVoice(VoiceHandle handle) = 0;
        virtual AudioResult DestroyVoice(VoiceHandle handle) = 0;
        virtual AudioResult GetVoiceState(VoiceHandle handle, AudioVoiceState& outState) const = 0;

        /**
         * @brief GameThread から、ボイスが再生した標本フレームの累計を取得する。
         * @details クリップの標本化周波数で数え、チャンネル数は掛けない。
         * AudioVoiceDesc::StartFrame で飛ばした分は除き、ループで繰り返した分は含める。
         * 再生開始前は 0、個別の一時停止中と全体停止中は止まった時点の値を返す。
         * 無効なハンドルには StaleHandle、Stopping・Drained・Quarantined には InvalidState を返す。
         * バックエンドから累計を取得できない場合は BackendFailure を返す。
         * 失敗時は outSamples を 0 にする。呼び手は Success のときだけ値を使う。
         */
        virtual AudioResult GetVoicePlayedSamples(VoiceHandle handle, uint64_t& outSamples) const = 0;

        virtual void Tick() = 0;
        virtual AudioResult Shutdown() = 0;
        [[nodiscard]] virtual AudioDiagnostics GetDiagnostics() const = 0;

        /**
         * @brief 再生範囲、ピッチ上限、送り先を指定してボイスを作成する。送り先が未作成なら Master、次いで出力へ送る。
         * @details desc.ReverbSendGain は有限で [0, 1]。非有限値や範囲外の値には InvalidState を返す。
         */
        virtual AudioResult CreateVoice(const Core::Container::TSharedPtr<AudioClipResource>& clip,
                                        const AudioVoiceDesc& desc,
                                        VoiceHandle& outHandle) = 0;

        /**
         * @brief 圧縮状態で常駐する音を GameThread で少しずつ復号して再生するボイスを作る。
         * @details desc の検査、送り先のバス、リバーブの送りは PCM の CreateVoice と同じ。
         * ループ時は desc の区間末尾でデコーダを区間先頭へシークする。休眠からの復帰時は
         * desc.StartFrame に再開位置を渡して作り直す。作成時に約 1 秒分をキューに入れ、以後は Tick が不足分を補う。
         * 再生中にキューが空になると、補充して再生が戻るまで無音で進む。空になった回数は StreamUnderrunCount に記録する。
         * ボイスは DestroyVoice、AbortVoice または Shutdown で破棄されるまでストリームを保持する。
         * stream または desc が無効な場合やデコーダを開けない場合は InvalidState、バックエンドの失敗は BackendFailure を返す。
         */
        virtual AudioResult CreateStreamVoice(const Core::Container::TSharedPtr<AudioStreamResource>& stream,
                                              const AudioVoiceDesc& desc,
                                              VoiceHandle& outHandle) = 0;

        /**
         * @brief 音量を線形倍率で設定する。
         * @details SetVoiceVolume、SetVoicePitch、SetVoicePan は Created、Submitted、Playing でのみ
         * バックエンドを呼ぶ。Stopping、Drained、Quarantined では InvalidState を返し、
         * 隔離されたボイスの寿命の境を守るためバックエンドに触れない。
         */
        virtual AudioResult SetVoiceVolume(VoiceHandle handle, float volume) = 0;
        /** @brief ピッチを半音単位で設定する。 */
        virtual AudioResult SetVoicePitch(VoiceHandle handle, float semitones) = 0;
        /** @brief パンを -1 の左から 1 の右まで等パワーで設定する。 */
        virtual AudioResult SetVoicePan(VoiceHandle handle, float pan) = 0;
        /** @brief バッファを保持したままボイスを一時停止する。Created・Submitted でも指定でき、その場合は再生開始を保留する。 */
        virtual AudioResult PauseVoice(VoiceHandle handle) = 0;
        /** @brief 個別の一時停止を解除する。Playing かつ全体停止が解除されていれば、開始待ちのボイスを開始し、開始済みのボイスを再開する。 */
        virtual AudioResult ResumeVoice(VoiceHandle handle) = 0;

        /**
         * @brief 奪取のために、ボイスを止めてすぐ破棄する。
         * @details Created、Submitted、Playing、Stopping、Drained のボイスに使える。
         * Playing ではバッファを捨てて停止した後、バックエンドのボイスを同期的に破棄する。
         * 成功するとハンドルは無効になり、計上済みのボイスは ActiveVoiceCount から減る。
         * 無効なハンドルには StaleHandle、Quarantined には InvalidState を返す。
         * 停止または破棄に失敗すると BackendFailure を返す。停止済みの停止失敗、
         * 不完全な停止結果、破棄失敗ではボイスを隔離する。
         */
        virtual AudioResult AbortVoice(VoiceHandle handle) = 0;

        /**
         * @brief 出力の左右の係数を線形でそのまま設定する(3D の定位で距離のゲインとパンを掛けた値を渡す)。
         * @details 各係数は有限で 0 以上。SetVoicePan と同じく Created・Submitted・Playing でのみバックエンドを呼ぶ。
         */
        virtual AudioResult SetVoiceOutputGains(VoiceHandle handle, float leftGain, float rightGain) = 0;
        /**
         * @brief 周波数比を直接設定する(ピッチとドップラーを掛けた値)。
         * @details 有限で 0 より大きい値を受け、作成時の上限と下限 1/1024 に丸めてバックエンドへ渡す。
         */
        virtual AudioResult SetVoiceFrequencyRatio(VoiceHandle handle, float ratio) = 0;

        /**
         * @brief 初期化後に GameThread でバスを作成する。Shutdown で全バスを破棄する。
         * @details Master は親を無視して出力へ送り、他のバスは作成済みの親へ送る。
         * 作成済みなら設定を保って AlreadyInState を返す。
         */
        virtual AudioResult CreateBus(AudioBusId bus, AudioBusId parent) = 0;
        /** @brief 初期化後に GameThread で、作成済みのバスの音量を有限で 0 以上の線形倍率に設定する。 */
        virtual AudioResult SetBusVolume(AudioBusId bus, float gain) = 0;

        /**
         * @brief 声に遮蔽の利得 (dB) とローパスの遮断周波数 (Hz) をすぐに適用する。平滑化は呼び手が行う。
         * @details SetVoiceVolume が指定した線形音量と、遮蔽の線形利得の積をバックエンドの音量にする。
         * 利得は [-120, 0] dB、遮断周波数は [20, 20000] Hz に丸める。非有限値には InvalidState を返す。
         * Created・Submitted・Playing でのみバックエンドを呼ぶ。Stopping・Drained・Quarantined では
         * バックエンドに触れず InvalidState を返す。無効なハンドルには StaleHandle を返す。
         */
        virtual AudioResult SetVoiceAcoustics(VoiceHandle handle, const VoiceAcousticParams& params) = 0;

        /**
         * @brief 初期化後に GameThread で、リバーブの値をバックエンドへ渡す。補間と送る間隔の間引きは呼び手（ミキサー）が行う。
         * @details 未初期化・終了後・IsValidAudioReverbPreset が偽なら InvalidState。バックエンドが失敗したら BackendFailure。
         */
        virtual AudioResult SetReverbParameters(const AudioReverbPreset& params) = 0;

        /**
         * @brief GameThread 専用。物理ボイスで鳴っている 3D の声の記録（遮蔽とリバーブの入力）を outVoices に詰め直す。
         * @details 記録の持ち主は論理サウンド層で、内容は ISoundSystem::GetSpatialVoices と同じ。要素の型は Audio/ISoundSystem.h にある。
         *          論理サウンド層が結び付いていなければ outVoices を空にする。
         */
        virtual void GetSpatialVoices(Core::Container::VariableArray<AudioSpatialVoiceRecord>& outVoices) const = 0;
    };
} // namespace NorvesLib::Modules::Audio

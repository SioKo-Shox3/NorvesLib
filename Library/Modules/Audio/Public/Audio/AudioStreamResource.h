#pragma once

#include "Asset/CookedAudioFormat.h"
#include "Audio/AudioDecoder.h"
#include "Audio/AudioTypes.h"
#include "Object/Reflection.h"
#include "Object/Resource.h"

namespace NorvesLib::Modules::Audio
{
    /// NVAUD v1 の Ogg Vorbis ペイロードを圧縮状態で保持する。
    class AudioStreamResource final : public Core::Resource
    {
        REFLECTION_CLASS(AudioStreamResource, Core::Resource)

    public:
        AudioStreamResource();
        explicit AudioStreamResource(const Core::FieldInitializer* initializer);
        explicit AudioStreamResource(const Core::IUnknown* sourceObject);
        explicit AudioStreamResource(Core::Asset::CookedAudioData audio);
        ~AudioStreamResource() override;

        void Initialize() override;
        void Finalize() override;
        bool Load() override;
        void Unload() override;
        [[nodiscard]] bool IsValid() const override;
        [[nodiscard]] size_t GetMemorySize() const override;

        /// 復号後の PCM16 の形式を返す。
        [[nodiscard]] const AudioPcmFormat& GetFormat() const noexcept;
        [[nodiscard]] uint64_t GetFrameCount() const noexcept;
        [[nodiscard]] bool HasLoop() const noexcept;
        [[nodiscard]] uint64_t GetLoopStartFrame() const noexcept;
        /// ループ範囲に含まれない最初のフレーム番号を返す。
        [[nodiscard]] uint64_t GetLoopEndFrame() const noexcept;
        [[nodiscard]] float GetGainDb() const noexcept;
        [[nodiscard]] Core::Asset::CookedAudioCategory GetCookedCategory() const noexcept;
        /// Unload 後に同じ音を作り直す場合は、事前に戻り値をコピーしておく。
        [[nodiscard]] const Core::Asset::CookedAudioData& GetCookedAudio() const noexcept;
        /// 圧縮ペイロードを含む元の AssetBlob を返す。写しはバイト列の所有権を共有する。
        [[nodiscard]] const Core::Asset::AssetBlob& GetSourceBlob() const noexcept;
        [[nodiscard]] Core::Container::Span<const uint8_t> GetEncodedBytes() const noexcept;

        /// ボイスごとに独立したデコーダを作る。資源が無効な場合や生成に失敗した場合は空を返す。
        /// デコーダが借りるバイト列を Unload 後も保持するため、デコーダを破棄するまで GetSourceBlob() の写しを保つこと。
        [[nodiscard]] Core::Container::TUniquePtr<IAudioDecoder> CreateDecoder() const;

    private:
        [[nodiscard]] bool HasValidPayload() const noexcept;

        Core::Asset::CookedAudioData m_Audio;
        AudioPcmFormat m_Format;
    };
}

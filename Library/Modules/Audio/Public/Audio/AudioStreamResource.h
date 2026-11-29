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
        [[nodiscard]] Core::Asset::CookedAudioCategory GetCookedCategory() const noexcept;
        [[nodiscard]] Core::Container::Span<const uint8_t> GetEncodedBytes() const noexcept;

        /// ボイスごとに独立したデコーダを作る。資源が無効な場合や生成に失敗した場合は空を返す。
        /// デコーダは圧縮バイト列を借用するため、呼び出し側はデコーダを破棄するまで資源の参照とロード状態を保つこと。
        [[nodiscard]] Core::Container::TUniquePtr<IAudioDecoder> CreateDecoder() const;

    private:
        [[nodiscard]] bool HasValidPayload() const noexcept;

        Core::Asset::CookedAudioData m_Audio;
        AudioPcmFormat m_Format;
    };
}

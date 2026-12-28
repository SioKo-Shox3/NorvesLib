#pragma once

#include "Audio/AudioTypes.h"
#include "Asset/AssetBlob.h"
#include "Asset/CookedAudioFormat.h"
#include "Container/Span.h"
#include "Object/Reflection.h"
#include "Object/Resource.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    class AudioClipResource final : public Core::Resource
    {
        REFLECTION_CLASS(AudioClipResource, Core::Resource)

    public:
        AudioClipResource();
        explicit AudioClipResource(const Core::FieldInitializer* initializer);
        explicit AudioClipResource(const Core::IUnknown* sourceObject);
        AudioClipResource(Core::Asset::AssetBlob pcmBlob, AudioPcmFormat format, uint64_t frameCount);
        explicit AudioClipResource(Core::Asset::CookedAudioData audio);
        ~AudioClipResource() override;

        void Initialize() override;
        void Finalize() override;
        bool Load() override;
        void Unload() override;
        [[nodiscard]] bool IsValid() const override;
        [[nodiscard]] size_t GetMemorySize() const override;
        [[nodiscard]] const AudioPcmFormat& GetFormat() const noexcept;
        [[nodiscard]] uint64_t GetFrameCount() const noexcept;
        [[nodiscard]] bool HasLoop() const noexcept;
        [[nodiscard]] uint64_t GetLoopStartFrame() const noexcept;
        /// ループ範囲に含まれない最初のフレーム番号を返す。
        [[nodiscard]] uint64_t GetLoopEndFrame() const noexcept;
        [[nodiscard]] float GetGainDb() const noexcept;
        [[nodiscard]] Core::Asset::CookedAudioCategory GetCookedCategory() const noexcept;
        [[nodiscard]] Core::Asset::AssetBlob GetPcmBlob() const;
        [[nodiscard]] Core::Container::Span<const uint8_t> GetPcmBytes() const noexcept;

    private:
        [[nodiscard]] bool HasValidPayload() const noexcept;

        Core::Asset::AssetBlob m_PcmBlob;
        AudioPcmFormat m_Format;
        uint64_t m_FrameCount = 0;
        uint64_t m_LoopStartFrame = 0;
        uint64_t m_LoopEndFrame = 0;
        float m_GainDb = 0.0f;
        bool m_bHasLoop = false;
        Core::Asset::CookedAudioCategory m_CookedCategory = Core::Asset::CookedAudioCategory::Unspecified;
    };
} // namespace NorvesLib::Modules::Audio

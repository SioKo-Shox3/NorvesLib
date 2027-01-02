// 連番画像の登録と非同期読み込みを GameThread で管理する。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"
#include "Rendering/ParticleFlipbook.h"
#include "Rendering/RenderResourcesFwd.h"

namespace NorvesLib::Core::Rendering
{
    enum class QualityTier : uint8_t;
}

namespace NorvesLib::Core::Particle
{
    struct VfxFlipbookImportSettings;

    class VfxFlipbookLibrary
    {
    public:
        VfxFlipbookLibrary() = default;
        VfxFlipbookLibrary(const VfxFlipbookLibrary&) = delete;
        VfxFlipbookLibrary& operator=(const VfxFlipbookLibrary&) = delete;
        VfxFlipbookLibrary(VfxFlipbookLibrary&&) noexcept = default;
        VfxFlipbookLibrary& operator=(VfxFlipbookLibrary&&) noexcept = default;

        /// 参照が残っている間は、返した番号をそのままフレームの表の添字に使える。
        uint32_t Acquire(const VfxFlipbookImportSettings& settings);
        void Release(uint32_t index);
        Rendering::ParticleFlipbookState GetState(uint32_t index) const;

        void Update(Rendering::TextureResources& textures);
        void BuildFrame(Rendering::QualityTier tier, Container::VariableArray<Rendering::ParticleFlipbookFrame>& out) const;

    private:
        struct Entry;
        Container::VariableArray<Container::TSharedPtr<Entry>> m_Entries;
        uint64_t m_ClearSerial = 0;
        bool m_bLoading = false;
    };
}

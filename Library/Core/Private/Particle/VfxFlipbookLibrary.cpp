// 連番画像を設定ごとに共有し、読み込み結果と再生設定を描画用の表に写す。
#include "Particle/VfxFlipbookLibrary.h"

#include "Logging/LogMacros.h"
#include "Particle/VfxEffectTypes.h"
#include "Particle/VfxSchema.h"
#include "RHI/FormatInfo.h"
#include "RHI/ITexture.h"
#include "Rendering/QualitySettings.h"
#include "Rendering/RenderResources.h"

#include <algorithm>

namespace NorvesLib::Core::Particle
{
    using Rendering::ParticleFlipbookFrame;
    using Rendering::ParticleFlipbookState;
    using Rendering::TextureColorEncoding;
    using Rendering::TextureHandle;

    namespace
    {
        bool SameSettings(const VfxFlipbookImportSettings& a, const VfxFlipbookImportSettings& b)
        {
            // 名前は定義の中で参照するためのもので、再生内容には影響しない。
            if (a.Texture != b.Texture || a.MotionTexture != b.MotionTexture || a.Content != b.Content ||
                a.Columns != b.Columns || a.Rows != b.Rows || a.FrameCount != b.FrameCount ||
                a.FramesPerSecond != b.FramesPerSecond || a.StartFrame != b.StartFrame || a.bLoop != b.bLoop ||
                a.MotionScale != b.MotionScale || a.DensityScale != b.DensityScale ||
                a.EmissionIntensity != b.EmissionIntensity || a.LightScale != b.LightScale ||
                a.Anisotropy != b.Anisotropy || a.ScatterColor != b.ScatterColor || a.ColorKeys.size() != b.ColorKeys.size())
            {
                return false;
            }
            for (size_t i = 0; i < a.ColorKeys.size(); ++i)
            {
                if (a.ColorKeys[i].Position != b.ColorKeys[i].Position || a.ColorKeys[i].Color != b.ColorKeys[i].Color)
                {
                    return false;
                }
            }
            return true;
        }

        bool HasWholePixelInEveryCell(uint32_t n, uint32_t g)
        {
            // シェーダーの ParticleFlipbookSampleCell と同じ式で、コマに丸ごと入る画素の範囲を求める。
            // その範囲が空だと、シェーダーは隣のコマの画素を読む。
            for (uint32_t c = 0; c < g; ++c)
            {
                const uint32_t first = (c * n + g - 1u) / g;
                const uint32_t end = ((c + 1u) * n) / g;
                if (first >= end)
                {
                    return false;
                }
            }
            return true;
        }

        bool IsUsableFlipbookTexture(const RHI::ITexture* texture, const VfxFlipbookImportSettings& settings, bool bLinear)
        {
            // sampler2D で読める 1 枚の絵で、各コマに丸ごと入る画素が段 0 に 1 つ以上必要。
            if (!texture || texture->GetArraySize() != 1 || texture->GetDepth() > 1 || texture->IsCubemap())
            {
                return false;
            }
            if (!HasWholePixelInEveryCell(texture->GetWidth(), settings.Columns) ||
                !HasWholePixelInEveryCell(texture->GetHeight(), settings.Rows))
            {
                return false;
            }
            // 密度、温度、移動量は sRGB の変換を通すと値が変わる。
            return !bLinear || !RHI::GetFormatInfo(texture->GetFormat()).bSrgb;
        }

        ParticleFlipbookFrame MakeFrame(const VfxFlipbookImportSettings& settings)
        {
            ParticleFlipbookFrame frame;
            frame.State = ParticleFlipbookState::Loading;
            switch (settings.Content)
            {
            case VfxFlipbookContent::ColorOpacity:
                frame.Content = Rendering::ParticleFlipbookContent::ColorOpacity;
                break;
            case VfxFlipbookContent::DensityTemperature:
                frame.Content = Rendering::ParticleFlipbookContent::DensityTemperature;
                break;
            }
            frame.Columns = settings.Columns;
            frame.Rows = settings.Rows;
            frame.FrameCount = settings.FrameCount;
            frame.StartFrame = settings.StartFrame;
            frame.FramesPerSecond = settings.FramesPerSecond;
            frame.bLoop = settings.bLoop;
            frame.MotionScale[0] = settings.MotionScale.x;
            frame.MotionScale[1] = settings.MotionScale.y;
            frame.DensityScale = settings.DensityScale;
            frame.EmissionIntensity = settings.EmissionIntensity;
            frame.LightScale = settings.LightScale;
            frame.Anisotropy = settings.Anisotropy;
            frame.ScatterColor[0] = settings.ScatterColor.x;
            frame.ScatterColor[1] = settings.ScatterColor.y;
            frame.ScatterColor[2] = settings.ScatterColor.z;

            static_assert(kVfxMaxFlipbookColorKeys <= Rendering::kParticleFlipbookMaxColorKeys);
            const auto* keys = settings.ColorKeys.data();
            const auto count = std::min<size_t>(settings.ColorKeys.size(), kVfxMaxFlipbookColorKeys);
            frame.ColorKeyCount = static_cast<uint32_t>(count);
            if (settings.ColorKeys.empty())
            {
                keys = GetVfxDefaultFlipbookColorKeys(frame.ColorKeyCount);
            }
            for (uint32_t i = 0; i < frame.ColorKeyCount; ++i)
            {
                const auto& key = keys[i];
                frame.ColorKeys[i] = {key.Position, {key.Color.x, key.Color.y, key.Color.z}};
            }
            return frame;
        }
    }

    struct VfxFlipbookLibrary::Entry
    {
        struct Image
        {
            // Empty は未要求、Loading は通知待ち。取り消し時は通知待ちの絵だけを要求し直す。
            ParticleFlipbookState State = ParticleFlipbookState::Empty;
            TextureHandle Handle{};
            uint64_t CancelSerial = 0;

            bool IsComplete() const
            {
                return State == ParticleFlipbookState::Ready || State == ParticleFlipbookState::Failed;
            }
        };

        VfxFlipbookImportSettings Settings;
        ParticleFlipbookFrame Frame;
        Image Main;
        Image Motion;
        uint32_t References = 1;
        bool bWarned = false;

        explicit Entry(const VfxFlipbookImportSettings& settings)
            : Settings(settings), Frame(MakeFrame(settings))
        {
        }

        static void Request(Rendering::TextureResources& textures, const Container::TSharedPtr<Entry>& entry, bool bMotion)
        {
            auto& image = bMotion ? entry->Motion : entry->Main;
            if (image.IsComplete())
            {
                return;
            }

            const auto cancelSerial = textures.GetAsyncTextureCancelSerial();
            if (image.State == ParticleFlipbookState::Loading && image.CancelSerial == cancelSerial)
            {
                return;
            }
            if (!textures.IsAcceptingAsyncTextureRequests())
            {
                return;
            }

            const auto& settings = entry->Settings;
            const auto& path = bMotion ? settings.MotionTexture : settings.Texture;
            const bool bLinear = bMotion || settings.Content == VfxFlipbookContent::DensityTemperature;
            const auto encoding = bLinear ? TextureColorEncoding::Default : TextureColorEncoding::Srgb;
            const auto clearSerial = textures.GetTextureClearSerial();
            const Container::TWeakPtr<Entry> weak = entry;
            image.CancelSerial = cancelSerial;
            image.State = ParticleFlipbookState::Loading;
            const uint32_t request = textures.LoadTextureAsync(
                "Assets/" + path,
                [weak, &textures, cancelSerial, clearSerial, bMotion, bLinear](TextureHandle handle)
                {
                    const auto current = weak.lock();
                    if (!current || cancelSerial != textures.GetAsyncTextureCancelSerial() ||
                        clearSerial != textures.GetTextureClearSerial())
                    {
                        return;
                    }
                    auto& result = bMotion ? current->Motion : current->Main;
                    const auto* texture = handle.IsValid() ? textures.GetRHITexture(handle) : nullptr;
                    if (!IsUsableFlipbookTexture(texture, current->Settings, bLinear))
                    {
                        result.State = ParticleFlipbookState::Failed;
                        return;
                    }
                    result.Handle = handle;
                    result.State = ParticleFlipbookState::Ready;
                },
                encoding);

            // キャッシュにあれば戻り値は 0 でも通知済み。受付が途中で閉じた場合は再開を待つ。
            if (request == 0 && image.State == ParticleFlipbookState::Loading)
            {
                const bool bCancelled = !textures.IsAcceptingAsyncTextureRequests() ||
                                        cancelSerial != textures.GetAsyncTextureCancelSerial();
                image.State = bCancelled ? ParticleFlipbookState::Empty : ParticleFlipbookState::Failed;
            }
        }

        void Finish()
        {
            // 両方の結果がそろうまで待ち、再生中に補間方式が変わるのを防ぐ。
            if (!Main.IsComplete() || (!Settings.MotionTexture.empty() && !Motion.IsComplete()))
            {
                return;
            }
            Frame.State = Main.State;
            Frame.Texture = Main.Handle;
            if (Main.State == ParticleFlipbookState::Ready)
            {
                Frame.MotionTexture = Motion.Handle;
            }
            if (bWarned)
            {
                return;
            }
            if (Main.State == ParticleFlipbookState::Failed)
            {
                NORVES_LOG_WARNING("VfxFlipbookLibrary", "主の絵を使えないため、絵を使わない従来の描き方に戻ります。path=%s",
                                   Settings.Texture.c_str());
                bWarned = true;
            }
            else if (Motion.State == ParticleFlipbookState::Failed)
            {
                NORVES_LOG_WARNING("VfxFlipbookLibrary", "動きの絵を使えないため、隣のコマと混ぜます。path=%s",
                                   Settings.MotionTexture.c_str());
                bWarned = true;
            }
        }
    };

    uint32_t VfxFlipbookLibrary::Acquire(const VfxFlipbookImportSettings& settings)
    {
        if (settings.Texture.empty())
        {
            return Rendering::kInvalidParticleFlipbook;
        }

        uint32_t freeIndex = static_cast<uint32_t>(m_Entries.size());
        for (uint32_t i = 0; i < m_Entries.size(); ++i)
        {
            const auto& entry = m_Entries[i];
            if (!entry)
            {
                freeIndex = (std::min)(freeIndex, i);
            }
            else if (SameSettings(entry->Settings, settings))
            {
                ++entry->References;
                return i;
            }
        }

        if (freeIndex == m_Entries.size())
        {
            m_Entries.emplace_back();
        }
        m_Entries[freeIndex] = Container::MakeShared<Entry>(settings);
        m_bLoading = true;
        return freeIndex;
    }

    void VfxFlipbookLibrary::Release(uint32_t index)
    {
        if (index >= m_Entries.size() || !m_Entries[index])
        {
            return;
        }
        if (--m_Entries[index]->References != 0)
        {
            return;
        }

        // テクスチャはキャッシュが所有する。登録だけを捨て、古い通知の弱い参照を失効させる。
        m_Entries[index].reset();
        while (!m_Entries.empty() && !m_Entries.back())
        {
            m_Entries.pop_back();
        }
    }

    ParticleFlipbookState VfxFlipbookLibrary::GetState(uint32_t index) const
    {
        return index < m_Entries.size() && m_Entries[index] ? m_Entries[index]->Frame.State : ParticleFlipbookState::Empty;
    }

    void VfxFlipbookLibrary::Update(Rendering::TextureResources& textures)
    {
        const auto clearSerial = textures.GetTextureClearSerial();
        const bool bCleared = m_ClearSerial != clearSerial;
        if (!m_bLoading && !bCleared)
        {
            return;
        }
        m_ClearSerial = clearSerial;
        m_bLoading = false;
        for (const auto& entry : m_Entries)
        {
            if (!entry)
            {
                continue;
            }
            if (bCleared)
            {
                entry->Main = {};
                entry->Motion = {};
                entry->Frame = MakeFrame(entry->Settings);
            }
            if (entry->Frame.State != ParticleFlipbookState::Loading)
            {
                continue;
            }

            Entry::Request(textures, entry, false);
            if (!entry->Settings.MotionTexture.empty())
            {
                Entry::Request(textures, entry, true);
            }
            entry->Finish();
            m_bLoading |= entry->Frame.State == ParticleFlipbookState::Loading;
        }
    }

    void VfxFlipbookLibrary::BuildFrame(Rendering::QualityTier tier, Container::VariableArray<ParticleFlipbookFrame>& out) const
    {
        out.clear();
        out.reserve(m_Entries.size());
        for (const auto& entry : m_Entries)
        {
            if (!entry)
            {
                out.emplace_back();
                continue;
            }

            auto& frame = out.emplace_back(entry->Frame);
            // High と Medium は動きの絵でコマのずれを補う。Low は隣のコマを混ぜるだけにして、
            // 1 画素あたりのテクスチャの読み出しを 3 回から 2 回に減らす。
            if (tier == Rendering::QualityTier::Low)
            {
                frame.MotionTexture = {};
            }
            frame.Interpolation = frame.MotionTexture.IsValid() ? Rendering::ParticleFlipbookInterpolation::Motion
                                                                : Rendering::ParticleFlipbookInterpolation::Blend;
        }
    }
}

// 文字の CPU 焼きとテクスチャ登録を順に進め、旧 atlas を描画フレームの寿命だけ保持する。
#include "UI/UiFontService.h"

#include "Container/Deque.h"
#include "Logging/LogMacros.h"
#include "Rendering/FramePacket.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Text/StringTable.h"
#include "Thread/JobSystem.h"
#include "UI/UiTextStyles.h"
#include <algorithm>
#include <utility>

namespace NorvesLib::Core::UI
{
    const uint32_t UiFontService::kRetireDelayFrames = Rendering::FRAME_PACKET_BUFFER_COUNT + 2;

    namespace
    {
        struct FontBake
        {
            Asset::AssetFileReader Reader;
            float UiScale;
            Container::VariableArray<UiFontBakeInput> Inputs;
            Container::VariableArray<UiFontBakeResult> Results;
            uint64_t StartTextureClearSerial = 0;
            uint64_t TextureCancelSerial = 0;
            uint64_t TextureClearSerial = 0;
            // 受付が閉じていて拒否された要求があれば、再開後に全スタイルを焼き直す。
            bool HadClosedRejection = false;

            void ReleaseAtlases(Rendering::TextureResources& textures)
            {
                for (const auto& result : Results)
                {
                    if (result.Atlas)
                    {
                        result.Atlas->Shutdown(textures);
                    }
                }
            }
        };

        // 呼び戻しはこの印と結果の添字を保持する。画素や焼きの結果の寿命は延ばさない。
        struct UploadLifetime
        {
            UiFontService* Owner;
            Rendering::TextureResources* Textures;
            uint64_t Generation = 0;
        };

        struct RetiredFont
        {
            UiRetiredFont Font;
            uint64_t RenderedFramesAtRetirement;
            uint32_t TicksLeft = UiFontService::kRetireDelayFrames;
        };

        void ReleaseRetiredFont(UiRetiredFont& font, Rendering::TextureResources& textures)
        {
            font.Atlas->Shutdown(textures);
        }
    }

    struct UiFontService::State
    {
        UiFontServiceDesc Desc;
        UiTextStyles& Styles;
        Rendering::TextureResources* Textures;
        Container::TSharedPtr<UploadLifetime> Lifetime;
        float TargetUiScale;
        uint64_t KnownTextureClearSerial;

        bool RebuildRequested = false;
        bool AllStyles = false;
        bool ChangedSinceTick = false;
        bool WarnedAboutJobs = false;
        float ElapsedSeconds = 0.0f;

        Container::TSharedPtr<FontBake> Bake;
        Thread::TaskPtr BakeTask;
        size_t PendingTextures = 0;
        Container::Deque<RetiredFont> Retired;

        void DiscardTextureRequests()
        {
            ++Lifetime->Generation;
            Bake->ReleaseAtlases(*Textures);
            Bake.reset();
            PendingTextures = 0;
        }

        void RequestRebuild(bool allStyles)
        {
            RebuildRequested = true;
            AllStyles |= allStyles;
            ChangedSinceTick = true;
            ElapsedSeconds = 0.0f;
        }
    };

    UiFontService::UiFontService() = default;

    UiFontService::~UiFontService()
    {
        Shutdown();
    }

    bool UiFontService::Bind(const UiFontServiceDesc& desc, UiTextStyles& styles, float bakedUiScale)
    {
        if (m_State)
        {
            LOG_WARNING("文字の焼き直しはすでに描画先に結び付けられています。結び直す前に Shutdown を呼んでください");
            return false;
        }
        if (!desc.RenderWorld)
        {
            LOG_WARNING("文字の焼き直しに使う描画先がないため、起動時の atlas のまま焼き直しません");
            return false;
        }
        auto* textures = &desc.RenderWorld->GetRenderResources().Textures();
        if (!styles.BindTextures(*textures))
        {
            LOG_WARNING("文字スタイルのテクスチャの登録先が描画先と異なるため、文字の焼き直しを開始できません");
            return false;
        }
        auto lifetime = Container::MakeShared<UploadLifetime>(this, textures);
        m_State = Container::MakeUnique<State>(desc, styles, textures, std::move(lifetime), bakedUiScale,
                                               textures->GetTextureClearSerial());
        SetDebounceSeconds(desc.DebounceSeconds);
        if (desc.Strings)
        {
            desc.Strings->OnLanguageChanged.Add(this, &UiFontService::HandleLanguageChanged);
        }
        return true;
    }

    void UiFontService::SetDebounceSeconds(float seconds)
    {
        if (m_State)
        {
            m_State->Desc.DebounceSeconds = (std::max)(0.0f, seconds);
        }
    }

    bool UiFontService::IsRebuildPending() const
    {
        return m_State && (m_State->RebuildRequested || m_State->Bake);
    }

    void UiFontService::HandleLanguageChanged(Container::AnsiStringView)
    {
        if (m_State->Styles.HasDefinitions())
        {
            m_State->RequestRebuild(true);
        }
    }

    void UiFontService::Tick(float realDeltaSeconds, float currentUiScale)
    {
        if (!m_State)
        {
            return;
        }
        auto& state = *m_State;
        const uint64_t renderedFrames = state.Desc.RenderWorld->GetRenderedFrameCount();
        for (auto& retired : state.Retired)
        {
            if (retired.TicksLeft > 0)
            {
                --retired.TicksLeft;
            }
            retired.RenderedFramesAtRetirement = (std::min)(retired.RenderedFramesAtRetirement, renderedFrames);
        }
        while (!state.Retired.empty())
        {
            auto& retired = state.Retired.front();
            if (retired.TicksLeft > 0 || renderedFrames - retired.RenderedFramesAtRetirement < kRetireDelayFrames)
            {
                break;
            }
            ReleaseRetiredFont(retired.Font, *state.Textures);
            state.Retired.pop_front();
        }
        if (!state.Styles.HasDefinitions())
        {
            return;
        }

        const uint64_t textureClearSerial = state.Textures->GetTextureClearSerial();
        if (textureClearSerial != state.KnownTextureClearSerial)
        {
            state.KnownTextureClearSerial = textureClearSerial;
            // CPU 焼き中はまだ登録していない。要求済みなら全件が届いていても反映せずに破棄する。
            if (state.Bake && !state.BakeTask)
            {
                state.DiscardTextureRequests();
            }
            LOG_WARNING("テクスチャ資源が消去されたため、文字の atlas を全スタイル焼き直します");
            state.RequestRebuild(true);
        }

        if (currentUiScale != state.TargetUiScale)
        {
            state.TargetUiScale = currentUiScale;
            state.RequestRebuild(false);
        }
        // 変化を観測したフレームの経過時間は、その変化より前の区間を含む。
        if (state.RebuildRequested && !state.ChangedSinceTick)
        {
            state.ElapsedSeconds += (std::max)(0.0f, realDeltaSeconds);
        }
        state.ChangedSinceTick = false;

        if (state.BakeTask)
        {
            if (state.BakeTask->IsCompleted() || state.BakeTask->IsCanceled())
            {
                state.BakeTask.reset();
                if (state.Bake->StartTextureClearSerial != state.Textures->GetTextureClearSerial())
                {
                    state.DiscardTextureRequests();
                    state.RequestRebuild(true);
                }
                else
                {
                    QueueTextures();
                }
            }
        }
        else if (state.Bake && state.PendingTextures > 0 &&
                 state.Bake->TextureCancelSerial != state.Textures->GetAsyncTextureCancelSerial())
        {
            state.DiscardTextureRequests();
            LOG_WARNING("文字のテクスチャ要求が取り消されたため、全スタイルを焼き直します");
            state.RequestRebuild(true);
        }
        else if (state.Bake && state.PendingTextures == 0)
        {
            ApplyTextures(renderedFrames);
        }
        if (!state.Bake && state.RebuildRequested && state.ElapsedSeconds >= state.Desc.DebounceSeconds &&
            state.Textures->IsAcceptingAsyncTextureRequests())
        {
            StartBake();
        }
    }

    void UiFontService::StartBake()
    {
        auto& state = *m_State;
        state.RebuildRequested = false;
        const bool allStyles = std::exchange(state.AllStyles, false);
        const auto retryAfterJobFailure = [&state, allStyles]
        {
            if (!state.WarnedAboutJobs)
            {
                LOG_WARNING("文字の焼き直しをジョブに渡せないため、旧 atlas を使い、待ち時間の後に提出し直します");
                state.WarnedAboutJobs = true;
            }
            state.Bake.reset();
            state.RebuildRequested = true;
            state.AllStyles |= allStyles;
            state.ElapsedSeconds = 0.0f;
        };
        if (!state.Desc.Jobs)
        {
            retryAfterJobFailure();
            return;
        }
        const StringTable basicCharacters;
        Container::VariableArray<UiFontBakeInput> inputs;
        if (!state.Styles.CollectBakeInputs(state.Desc.Strings ? *state.Desc.Strings : basicCharacters,
                                           state.TargetUiScale, allStyles, inputs))
        {
            LOG_WARNING("文字の焼き直しに必要な入力を集められません。uiScale=%g", state.TargetUiScale);
            return;
        }
        if (inputs.empty())
        {
            Container::VariableArray<UiRetiredFont> retired;
            state.Styles.ReplaceBakedStyles({}, state.TargetUiScale, state.KnownTextureClearSerial, retired);
            return;
        }

        state.Bake = Container::MakeShared<FontBake>(state.Desc.Reader, state.TargetUiScale, std::move(inputs));
        state.Bake->StartTextureClearSerial = state.Textures->GetTextureClearSerial();
        auto task = Thread::Task::Create([bake = state.Bake]
        {
            UiTextStyles::BakeCpu(bake->Inputs, bake->Reader, bake->Results);
        });
        if (!state.Desc.Jobs->SubmitTask(task))
        {
            retryAfterJobFailure();
            return;
        }
        state.WarnedAboutJobs = false;
        state.BakeTask = std::move(task);
    }

    void UiFontService::QueueTextures()
    {
        auto& state = *m_State;
        state.Bake->TextureCancelSerial = state.Textures->GetAsyncTextureCancelSerial();
        state.Bake->TextureClearSerial = state.Textures->GetTextureClearSerial();
        const auto& results = state.Bake->Results;
        const uint64_t generation = ++state.Lifetime->Generation;
        for (size_t i = 0; i < results.size(); ++i)
        {
            const auto& result = results[i];
            if (!result.bSucceeded)
            {
                continue; // BakeCpu が失敗したスタイル名を記録する。
            }
            const auto onReady = [life = state.Lifetime, generation, i](Rendering::TextureHandle handle)
            {
                if (!life->Owner || life->Generation != generation)
                {
                    if (handle.IsValid())
                    {
                        life->Textures->ReleaseTexture(handle);
                    }
                    return;
                }
                auto& active = *life->Owner->m_State;
                if (!active.Bake->Results[i].Atlas->AdoptTexture(handle) && handle.IsValid())
                {
                    life->Textures->ReleaseTexture(handle);
                }
                --active.PendingTextures;
            };
            if (state.Textures->CreateTextureAsyncFromPixels(
                    UiTextStyles::MakeAtlasTextureCreateInfo(*result.Atlas), result.Atlas->GetPixels(), onReady) != 0)
            {
                ++state.PendingTextures;
            }
            else if (state.Textures->IsAcceptingAsyncTextureRequests())
            {
                LOG_WARNING("文字のテクスチャ要求が形の検証で拒否されたため、旧 atlas のまま出し直しません。style=%s", result.Style.c_str());
            }
            else
            {
                state.Bake->HadClosedRejection = true;
                LOG_WARNING("文字のテクスチャ要求の受付が閉じているため、受付再開後に出し直します。style=%s", result.Style.c_str());
            }
        }
    }

    void UiFontService::ApplyTextures(uint64_t renderedFrames)
    {
        auto& state = *m_State;
        auto bake = std::move(state.Bake);
        auto& results = bake->Results;
        const size_t count = std::count_if(results.begin(), results.end(), [](const UiFontBakeResult& result)
        {
            const bool ready = result.bSucceeded && result.Atlas && result.Atlas->IsValid();
            if (result.bSucceeded && !ready)
            {
                LOG_WARNING("文字のテクスチャを作成できないため旧 atlas を使います。style=%s", result.Style.c_str());
            }
            return ready;
        });

        // 省略したスタイルと失敗したスタイルを区別できるよう、失敗も含めて渡す。
        Container::VariableArray<UiRetiredFont> retired;
        state.Styles.ReplaceBakedStyles(std::move(results), bake->UiScale, bake->TextureClearSerial, retired);
        if (bake->HadClosedRejection)
        {
            state.RequestRebuild(true);
        }
        if (count == 0)
        {
            LOG_WARNING("文字の焼き直しに失敗したため旧 atlas で描き続けます");
            return;
        }
        for (auto& font : retired)
        {
            state.Retired.emplace_back(std::move(font), renderedFrames);
        }
        LOG_INFO("文字の atlas を差し替えました。styles=%zu uiScale=%g", count, bake->UiScale);
    }

    void UiFontService::Shutdown()
    {
        if (!m_State)
        {
            return;
        }
        auto& state = *m_State;
        if (state.Desc.Strings)
        {
            state.Desc.Strings->OnLanguageChanged.Remove(this, &UiFontService::HandleLanguageChanged);
        }
        if (state.BakeTask)
        {
            state.BakeTask->Wait();
        }
        state.Lifetime->Owner = nullptr;
        if (state.Bake)
        {
            state.Bake->ReleaseAtlases(*state.Textures);
        }
        for (auto& retired : state.Retired)
        {
            ReleaseRetiredFont(retired.Font, *state.Textures);
        }
        m_State.reset();
    }
}

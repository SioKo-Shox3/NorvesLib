// 文字の CPU 焼きとテクスチャ登録を順に進め、旧 atlas を描画フレームの寿命だけ保持する。
#include "UI/UiFontService.h"

#include "Container/Deque.h"
#include "Logging/LogMacros.h"
#include "Rendering/FramePacket.h"
#include "Rendering/RenderResources.h"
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
            uint32_t FramesLeft = UiFontService::kRetireDelayFrames;
        };

        void ReleaseRetiredFont(UiRetiredFont& font, Rendering::TextureResources& textures)
        {
            // CPU で焼いた atlas の登録ハンドルは、スタイル表が別に所有する。
            if (font.Texture.IsValid())
            {
                textures.ReleaseTexture(font.Texture);
            }
            font.Atlas->Shutdown(textures);
        }
    }

    struct UiFontService::State
    {
        UiFontServiceDesc Desc;
        UiTextStyles& Styles;
        Container::TSharedPtr<UploadLifetime> Lifetime;
        float TargetUiScale;

        bool RebuildRequested = false;
        bool AllStyles = false;
        bool ChangedSinceTick = false;
        bool WarnedAboutJobs = false;
        float ElapsedSeconds = 0.0f;

        Container::TSharedPtr<FontBake> Bake;
        Thread::TaskPtr BakeTask;
        size_t PendingTextures = 0;
        Container::Deque<RetiredFont> Retired;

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
        if (m_State)
        {
            Shutdown(*m_State->Desc.Textures);
        }
    }

    void UiFontService::Bind(const UiFontServiceDesc& desc, UiTextStyles& styles, float bakedUiScale)
    {
        if (m_State)
        {
            Shutdown(*m_State->Desc.Textures);
        }
        if (!desc.Textures)
        {
            return;
        }
        auto lifetime = Container::MakeShared<UploadLifetime>(this, desc.Textures);
        m_State = Container::MakeUnique<State>(desc, styles, std::move(lifetime), bakedUiScale);
        SetDebounceSeconds(desc.DebounceSeconds);
        if (desc.Strings)
        {
            desc.Strings->OnLanguageChanged.Add(this, &UiFontService::HandleLanguageChanged);
        }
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
        for (auto& retired : state.Retired)
        {
            --retired.FramesLeft;
        }
        while (!state.Retired.empty() && state.Retired.front().FramesLeft == 0)
        {
            ReleaseRetiredFont(state.Retired.front().Font, *state.Desc.Textures);
            state.Retired.pop_front();
        }
        if (!state.Styles.HasDefinitions())
        {
            return;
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
                QueueTextures();
            }
        }
        else if (state.Bake && state.PendingTextures == 0)
        {
            ApplyTextures();
        }
        if (!state.Bake && state.RebuildRequested && state.ElapsedSeconds >= state.Desc.DebounceSeconds)
        {
            StartBake();
        }
    }

    void UiFontService::StartBake()
    {
        auto& state = *m_State;
        state.RebuildRequested = false;
        const bool allStyles = std::exchange(state.AllStyles, false);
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
            state.Styles.ReplaceBakedStyles({}, state.TargetUiScale, retired);
            return;
        }

        state.Bake = Container::MakeShared<FontBake>(state.Desc.Reader, state.TargetUiScale, std::move(inputs));
        const auto bakeCpu = [bake = state.Bake]
        {
            UiTextStyles::BakeCpu(bake->Inputs, bake->Reader, bake->Results);
        };
        if (state.Desc.Jobs)
        {
            auto task = Thread::Task::Create(bakeCpu);
            if (state.Desc.Jobs->SubmitTask(task))
            {
                state.BakeTask = std::move(task);
                return;
            }
        }
        if (!state.WarnedAboutJobs)
        {
            LOG_WARNING("文字の焼き直しをジョブに渡せないため、ゲームスレッドで焼きます");
            state.WarnedAboutJobs = true;
        }
        bakeCpu();
        QueueTextures();
    }

    void UiFontService::QueueTextures()
    {
        auto& state = *m_State;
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
                active.Bake->Results[i].Texture = handle;
                --active.PendingTextures;
            };
            if (state.Desc.Textures->CreateTextureAsyncFromPixels(
                    UiTextStyles::MakeAtlasTextureCreateInfo(*result.Atlas), result.Atlas->GetPixels(), onReady) != 0)
            {
                ++state.PendingTextures;
            }
        }
    }

    void UiFontService::ApplyTextures()
    {
        auto& state = *m_State;
        auto bake = std::move(state.Bake);
        auto& results = bake->Results;
        const auto invalid = std::remove_if(results.begin(), results.end(), [](const UiFontBakeResult& result)
        {
            if (result.bSucceeded && !result.Texture.IsValid())
            {
                LOG_WARNING("文字のテクスチャを作成できないため旧 atlas を使います。style=%s", result.Style.c_str());
            }
            return !result.Texture.IsValid();
        });
        results.erase(invalid, results.end());
        if (results.empty())
        {
            LOG_WARNING("文字の焼き直しに失敗したため旧 atlas で描き続けます");
            return;
        }

        Container::VariableArray<UiRetiredFont> retired;
        [[maybe_unused]] const size_t count = results.size();
        state.Styles.ReplaceBakedStyles(std::move(results), bake->UiScale, retired);
        for (auto& font : retired)
        {
            state.Retired.emplace_back(std::move(font));
        }
        LOG_INFO("文字の atlas を差し替えました。styles=%zu uiScale=%g", count, bake->UiScale);
    }

    void UiFontService::Shutdown(Rendering::TextureResources& textures)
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
            for (const auto& result : state.Bake->Results)
            {
                if (result.Texture.IsValid())
                {
                    textures.ReleaseTexture(result.Texture);
                }
            }
        }
        for (auto& retired : state.Retired)
        {
            ReleaseRetiredFont(retired.Font, textures);
        }
        m_State.reset();
    }
}

// 確認ビューア専用の骨格ランタイムで試行先を切り替え、読み込み結果を受け取る。
#include "GameModes/AssetPreview/AssetPreviewReloadSkeletal.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Animation/SkeletalAssetRuntime.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Thread/JobSystem.h"
#include "Core/Public/Thread/Thread.h"
#include "GameModes/AssetPreview/AssetPreviewLayout.h"

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace C = Core::Container;
    namespace Thread = NorvesLib::Thread;
    using Core::SkeletalRuntimeStatus;

    AssetPreviewReloadSkeletal::AssetPreviewReloadSkeletal() = default;

    AssetPreviewReloadSkeletal::~AssetPreviewReloadSkeletal()
    {
        Shutdown();
    }

    bool AssetPreviewReloadSkeletal::Begin(const C::String& attemptDirectory, const C::String& manifestPath,
                                           const C::String& logicalPath, C::String& outReason)
    {
        outReason.clear();
        if (!m_Loads.GetResults().empty())
        {
            outReason = "reload_busy";
            return false;
        }

        // 取り消した要求も完了を回収するまではスナップショットを切り替えられない。
        if (m_Runtime && m_Runtime->GetPendingCount() != 0)
        {
            (void)m_Runtime->FlushCompleted();
            if (m_Runtime->GetPendingCount() != 0)
            {
                outReason = "reload_busy";
                return false;
            }
        }

        C::VariableArray<uint8_t> bytes;
        if (!Core::Platform::ReadFileBytes(manifestPath, bytes).bSuccess)
        {
            outReason = "manifest_read_failed";
            return false;
        }
        const C::String manifestText(C::StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        auto assets = C::MakeShared<Core::Asset::AssetSystem>(attemptDirectory);
        if (!assets->LoadManifestFromJsonText(manifestText, C::AnsiStringView(manifestPath)))
        {
            outReason = "manifest_parse_failed";
            return false;
        }

        if (!m_Runtime)
        {
            m_Runtime = C::MakeUnique<Core::SkeletalAssetRuntime>();
            if (m_Runtime->Bind(Core::GEngine.GetResourceRegistry(), Thread::JobSystem::Get(), assets,
                                Thread::Thread::GetCurrentThreadId()) != SkeletalRuntimeStatus::Success)
            {
                m_Runtime.reset();
                outReason = "skeletal_runtime_bind_failed";
                return false;
            }
        }
        else
        {
            const auto status = m_Runtime->SetSnapshot(assets);
            if (status != SkeletalRuntimeStatus::Success && status != SkeletalRuntimeStatus::Unchanged)
            {
                outReason = status == SkeletalRuntimeStatus::Busy ? "reload_busy" : "skeletal_snapshot_failed";
                return false;
            }
        }

        m_Loads.Start(*m_Runtime, {logicalPath}, {});
        return true;
    }

    AssetPreviewReloadSkeletalPoll AssetPreviewReloadSkeletal::Poll(AssetPreviewSkeletalResult& outResult,
                                                                    C::String& outReason)
    {
        using PollState = AssetPreviewReloadSkeletalPoll;
        outReason.clear();
        if (!m_Runtime)
        {
            return PollState::Idle;
        }

        // エンジンは専用ランタイムの完了を配送しない。取り消した要求もここで回収する。
        const auto flushed = m_Runtime->FlushCompleted();
        const auto& results = m_Loads.GetResults();
        if (results.empty())
        {
            return PollState::Idle;
        }
        if (flushed.Status != SkeletalRuntimeStatus::Success || flushed.CallbackExceptions != 0)
        {
            Cancel();
            outReason = "skeletal_resource_load_failed";
            return PollState::Failed;
        }
        if (!m_Loads.IsComplete())
        {
            return PollState::Pending;
        }

        const auto& result = results.front();
        if (!result.Asset)
        {
            outReason = result.MissingReason.empty() ? "skeletal_resource_load_failed" : result.MissingReason;
        }
        else if (!IsValidAssetPreviewBounds(result.BindBounds))
        {
            outReason = "invalid_bounds";
        }
        else
        {
            outResult = result;
        }
        Cancel();
        return outReason.empty() ? PollState::Succeeded : PollState::Failed;
    }

    void AssetPreviewReloadSkeletal::Cancel()
    {
        m_Loads.Cancel();
    }

    void AssetPreviewReloadSkeletal::Shutdown()
    {
        Cancel();
        if (m_Runtime)
        {
            m_Runtime->Close();
            (void)m_Runtime->Drain();
            m_Runtime.reset();
        }
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

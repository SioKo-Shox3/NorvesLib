// 確認ビューアで元のファイルの変更を検知し、資産を 1 件ずつ焼き直して表示を差し替える。
#include "GameModes/AssetPreview/AssetPreviewReload.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Animation/AnimationClipResource.h"
#include "Core/Public/Animation/SkeletalAssetResource.h"
#include "Core/Public/Container/Set.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Platform/PlatformString.h"
#include "GameModes/AssetPreview/AssetPreviewAttemptManifest.h"
#include "GameModes/AssetPreview/AssetPreviewBvhSettings.h"
#include "GameModes/AssetPreview/AssetPreviewMode.h"
#include "GameModes/AssetPreview/AssetPreviewReloadModel.h"
#include "GameModes/AssetPreview/AssetPreviewReport.h"
#include "GameModes/AssetPreview/AssetPreviewSkinMaterials.h"
#include "GameModes/AssetPreview/AssetPreviewSwap.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <Windows.h>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace C = Core::Container;
    namespace Platform = Core::Platform;
    namespace Keys = AssetPreviewReportKeys;

    namespace
    {
        // FileChangeWatcher と同じく、比較するときだけ大文字にそろえる。
        C::WideString WatchKey(const C::String& path)
        {
            C::WideString key;
            if (Platform::Utf8ToWide(path, key))
            {
                std::replace(key.begin(), key.end(), L'\\', L'/');
                CharUpperBuffW(key.begin(), static_cast<DWORD>(key.size()));
            }
            return key;
        }

        C::VariableArray<C::WideString> MakeWatchKeys(const AssetPreviewReloadSource& source)
        {
            C::VariableArray<C::WideString> keys;
            for (const auto& path : source.WatchPaths)
            {
                keys.push_back(WatchKey(path));
            }
            std::sort(keys.begin(), keys.end());
            keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
            return keys;
        }

        void AppendField(C::StringBuilder& line, const char* key, C::StringView value)
        {
            line.Append(' ').Append(key).Append('=');
            AppendAssetPreviewReportValue(line, value);
        }

        void AppendAttempt(C::StringBuilder& line, const C::String& path, uint32_t version)
        {
            AppendField(line, Keys::Path, path);
            line.AppendFormat(" %s=%u", Keys::Version, version);
        }

        void LogReloadWarning(const C::String& path, const AssetPreviewReloadStatus& status)
        {
            C::StringBuilder line(Keys::ReloadWarning);
            AppendAttempt(line, path, status.DisplayedVersion);
            AppendField(line, Keys::Reason, status.LastWarning);
            if (!status.MissingClips.empty())
            {
                C::StringBuilder clips;
                for (const auto& name : status.MissingClips)
                {
                    if (clips.Length() != 0)
                    {
                        clips.Append(',');
                    }
                    clips.Append(name);
                }
                AppendField(line, Keys::Clips, clips.ToString());
            }
            LOG_WARNING("%s", line.ToString().c_str());
        }

        C::VariableArray<C::String> CollectClipNames(const AssetPreviewInstance& instance)
        {
            C::VariableArray<C::String> names;
            if (!instance.bSkeletal || !instance.Skeletal || !instance.Skeletal->Asset)
            {
                return names;
            }
            const auto& asset = *instance.Skeletal->Asset;
            for (size_t i = 0; i < asset.GetClipCount(); ++i)
            {
                if (const auto clip = asset.GetClip(i); clip && !clip->GetClip().Name.empty())
                {
                    names.push_back(clip->GetClip().Name);
                }
            }
            return names;
        }
    } // namespace

    AssetPreviewReloader::~AssetPreviewReloader()
    {
        Shutdown();
    }

    bool AssetPreviewReloader::TryGetLastSwappedIndex(size_t& outIndex) const
    {
        if (m_SwapCount == 0)
        {
            return false;
        }
        outIndex = m_LastSwappedIndex;
        return true;
    }

    void AssetPreviewReloader::Start(Context&, AssetPreviewData& data)
    {
        Shutdown();
        String tried;
        if (Core::Asset::IsCookedOnly(Core::GEngine.GetAssetFallbackPolicy(), Core::Asset::AssetKind::Model))
        {
            m_DisabledReason = "cooked_only";
        }
        else if (!Core::Asset::FileChangeWatcher::IsEnabled())
        {
            m_DisabledReason = "watcher_unavailable";
        }
        else if (!FindAssetCookExecutable(m_Executable, tried))
        {
            m_DisabledReason = "assetcook_missing";
        }
        m_bEnabled = m_DisabledReason.empty();
        if (!m_bEnabled)
        {
            C::StringBuilder line(Keys::ReloadDisabled);
            AppendField(line, Keys::Reason, m_DisabledReason);
            if (m_DisabledReason == "assetcook_missing")
            {
                AppendField(line, Keys::Tried, tried);
            }
            LOG_WARNING("%s", line.ToString().c_str());
        }

        m_Assets.resize(data.m_Instances.size());
        m_Statuses.resize(data.m_Instances.size());
        for (size_t i = 0; i < data.m_Instances.size(); ++i)
        {
            const auto& instance = data.m_Instances[i];
            auto& asset = m_Assets[i];
            auto& status = m_Statuses[i];
            asset.State.DisplayedVersion = instance.Version;
            status.DisplayedVersion = instance.Version;
            if (!m_bEnabled)
            {
                status.DisabledReason = m_DisabledReason;
                continue;
            }
            if (!ResolveAssetPreviewReloadSource(instance.Path, instance.bSkeletal, asset.Source, status.DisabledReason))
            {
                C::StringBuilder line(Keys::ReloadDisabled);
                AppendField(line, Keys::Path, instance.Path);
                AppendField(line, Keys::Reason, status.DisabledReason);
                LOG_WARNING("%s", line.ToString().c_str());
                continue;
            }
            if (!asset.Source.BvhSettingsError.empty())
            {
                status.LastWarning = "bvh_settings_invalid:" + asset.Source.BvhSettingsError;
                LogReloadWarning(instance.Path, status);
            }
            status.bEnabled = true;
            asset.Name = MakeAssetViewerAssetName(i, instance.Path);
            asset.WatchSourcePath = asset.Source.SourcePath;
            asset.WatchKeys = MakeWatchKeys(asset.Source);
            AddWatchPaths(asset.Source);
        }
        if (m_bEnabled)
        {
            // 開始時だけ全資産の比較の基準を取る。監視先は冒頭の Shutdown で消去済み。
            m_LastPoll = Clock::now();
            C::VariableArray<Core::Asset::FileChangeEvent> baseline;
            m_Watcher.Poll(0.0, baseline);
            LogWatchReady();
        }
    }

    void AssetPreviewReloader::AddWatchPaths(const AssetPreviewReloadSource& source)
    {
        for (const auto& path : source.WatchPaths)
        {
            m_Watcher.AddFile(path);
        }
    }

    void AssetPreviewReloader::LogWatchReady()
    {
        m_bWatchReadyPending = false;
        for (size_t i = 0; i < m_Assets.size(); ++i)
        {
            auto& asset = m_Assets[i];
            if (!m_Statuses[i].bEnabled || asset.bWatchReadyLogged)
            {
                continue;
            }
            const auto content = m_Watcher.QuerySettledContent(asset.WatchSourcePath);
            if (content.State != Core::Asset::FileSettleState::Settled || !content.bExists)
            {
                m_bWatchReadyPending = true;
                continue;
            }

            C::StringBuilder line(Keys::WatchReady);
            AppendField(line, Keys::Path, asset.Source.LogicalPath);
            AppendField(line, Keys::Source, asset.WatchSourcePath);
            LOG_INFO("%s", line.ToString().c_str());
            asset.bWatchReadyLogged = true;
        }
    }

    void AssetPreviewReloader::PollChanges()
    {
        const auto now = Clock::now();
        const double elapsed = std::chrono::duration<double>(now - m_LastPoll).count();
        m_LastPoll = now;
        C::VariableArray<Core::Asset::FileChangeEvent> events;
        m_Watcher.Poll(std::isfinite(elapsed) && elapsed >= 0.0 ? elapsed : 0.0, events);
        for (const auto& event : events)
        {
            const auto key = WatchKey(event.Path);
            for (size_t i = 0; i < m_Assets.size(); ++i)
            {
                auto& asset = m_Assets[i];
                if (!std::binary_search(asset.WatchKeys.begin(), asset.WatchKeys.end(), key))
                {
                    continue;
                }

                // 確定を待つ間に参照先が変わった可能性があるため、保存した一覧を捨てて次の試行開始時に調べ直す。
                asset.ClearSettleWait();
                if (NotifyAssetViewerSourceChanged(asset.State) == AssetViewerReloadAction::StartCook &&
                    std::find(m_Queue.begin(), m_Queue.end(), i) == m_Queue.end())
                {
                    m_Queue.push_back(i);
                }
            }
        }
    }

    void AssetPreviewReloader::Tick(Context& ctx, AssetPreviewData& data)
    {
        if (!m_bEnabled)
        {
            return;
        }
        PollChanges();
        // 初回の読み取りに失敗した場合、後から基準が取れても変更通知は届かない。
        if (m_bWatchReadyPending)
        {
            LogWatchReady();
        }
        if (m_Queue.empty())
        {
            return;
        }
        switch (m_Assets[m_Queue.front()].State.Phase)
        {
        case AssetViewerReloadPhase::Idle:
            BeginAttempt();
            break;
        case AssetViewerReloadPhase::Cooking:
            PollCook(ctx, data);
            break;
        case AssetViewerReloadPhase::Loading:
            PollSkeletal(ctx, data);
            break;
        }
    }

    AssetPreviewReloader::RootContents AssetPreviewReloader::QueryRootContents(const String& sourcePath, bool bSkeletal) const
    {
        const auto query = [this](const String& path) -> AssetPreviewFileContent
        {
            const auto content = m_Watcher.QuerySettledContent(path);
            return {content.State == Core::Asset::FileSettleState::Settled, content.bExists, content.Hash};
        };

        RootContents roots;
        roots.SourcePath = sourcePath;
        roots.Model = query(sourcePath);
        roots.ImportSettings = query(sourcePath + AssetPreviewImportSettingsSuffix);
        if (bSkeletal)
        {
            roots.BvhSettings = query(sourcePath + AssetPreviewBvhSettingsSuffix);
        }
        return roots;
    }

    bool AssetPreviewReloader::AreWatchPathsSettled(C::Span<const String> paths) const
    {
        return std::all_of(paths.begin(), paths.end(), [this](const String& path)
        {
            return m_Watcher.QuerySettledContent(path).State == Core::Asset::FileSettleState::Settled;
        });
    }

    void AssetPreviewReloader::DeferAttempt()
    {
        if (m_Queue.size() > 1)
        {
            const size_t index = m_Queue.front();
            m_Queue.pop_front();
            m_Queue.push_back(index);
        }
    }

    void AssetPreviewReloader::BeginAttempt()
    {
        const size_t index = m_Queue.front();
        auto& asset = m_Assets[index];
        // 保存途中のモデルや設定から参照先を拾わないよう、まず監視で確定した内容だけを調べる。
        const bool bSkeletal = asset.Source.bSkeletal;
        auto roots = QueryRootContents(asset.WatchSourcePath, bSkeletal);
        if (!roots.Model.bKnown || !roots.ImportSettings.bKnown || (bSkeletal && !roots.BvhSettings.bKnown))
        {
            DeferAttempt();
            return;
        }

        if (!asset.SettleWaitPaths.empty())
        {
            // 初回の確定や同じ内容への復元では通知が来ない。古い一覧で参照から外れたファイルを待たない。
            if (roots == asset.SettleWaitRoots && !AreWatchPathsSettled(asset.SettleWaitPaths))
            {
                DeferAttempt();
                return;
            }
            asset.ClearSettleWait();
        }

        AssetPreviewReloadSource source;
        String reason;
        bool bResolved = false;
        if (!roots.Model.bExists)
        {
            // 削除が確定したときだけ試行を数えて失敗を記録し、再作成の通知を待つ。
            reason = "source_missing";
        }
        else
        {
            bResolved = ResolveAssetPreviewReloadSource(asset.Source.LogicalPath, bSkeletal, source, reason);
            if (!bResolved && reason == "source_missing")
            {
                DeferAttempt();
                return;
            }
        }

        if (bResolved)
        {
            if (source.SourcePath != roots.SourcePath)
            {
                roots = QueryRootContents(source.SourcePath, bSkeletal);
            }

            // 監視の直後に保存が始まることもある。新しいパスにまだ比較の基準がなければ、登録後に確定を待つ。
            if (!source.ModelContent.bExists || (roots.Model.bKnown && source.ModelContent != roots.Model) ||
                (bSkeletal && !source.BvhSettingsContent.bKnown) ||
                (roots.BvhSettings.bKnown && source.BvhSettingsContent != roots.BvhSettings))
            {
                DeferAttempt();
                return;
            }

            asset.WatchSourcePath = source.SourcePath;
            auto keys = MakeWatchKeys(source);
            if (keys != asset.WatchKeys)
            {
                asset.WatchKeys = std::move(keys);
                // ほかの資産で確定を待っている変更を保つ。参照が外れたパスの通知は WatchKeys で除く。
                AddWatchPaths(source);
            }

            // 追加した監視先の初回観測では変更が通知されないため、比較の基準が確定してから焼く。
            if (!AreWatchPathsSettled(source.WatchPaths))
            {
                asset.SettleWaitPaths = std::move(source.WatchPaths);
                asset.SettleWaitRoots = std::move(roots);
                DeferAttempt();
                return;
            }
        }

        auto& status = m_Statuses[index];
        const uint32_t version = BeginAssetViewerCook(asset.State);
        status.Phase = asset.State.Phase;
        status.AttemptCount = asset.State.AttemptCount;
        C::StringBuilder line(Keys::ReloadStart);
        AppendAttempt(line, asset.Source.LogicalPath, version);
        line.AppendFormat(" %s=%u", Keys::Attempt, status.AttemptCount);
        LOG_INFO("%s", line.ToString().c_str());
        if (!bResolved)
        {
            Fail(reason);
            return;
        }

        asset.Source = std::move(source);
        if (asset.Source.bSkeletal && !asset.Source.BvhSettingsError.empty())
        {
            Fail("bvh_settings_invalid:" + asset.Source.BvhSettingsError);
            return;
        }
        if (m_SessionRoot.empty() && !MakeAssetPreviewReloadSessionRoot(m_SessionRoot))
        {
            Fail("session_directory_failed");
            return;
        }
        const auto attemptName = C::StringBuilder().AppendFormat("a%u", status.AttemptCount).ToString();
        m_Attempt.Directory = Platform::JoinPath(Platform::JoinPath(m_SessionRoot, asset.Name), attemptName);
        if (!Platform::CreateDirectories(m_Attempt.Directory).bSuccess)
        {
            Fail("attempt_directory_failed");
            return;
        }
        m_Attempt.VersionedPath = MakeAssetViewerVersionedPath(asset.Name, version);
        BuildAssetPreviewCookSteps(asset.Source, m_Attempt.Directory, m_Attempt.VersionedPath, m_Attempt.Steps);
        m_Attempt.CookStartedAt = Clock::now();
        SpawnStep();
    }

    void AssetPreviewReloader::SpawnStep()
    {
        const auto& step = m_Attempt.Steps[m_Attempt.StepIndex];
        uint32_t error = 0;
        m_Attempt.Process = Platform::SpawnProcess(m_Executable, step.Arguments, m_Attempt.Directory,
                                                   step.OutputLogPath, &error);
        if (!m_Attempt.Process.IsValid())
        {
            Fail(C::StringBuilder("cook_spawn_failed:").Append(step.Label).AppendFormat(":%u", error).ToString());
            return;
        }
        m_Attempt.LastLogPath = step.OutputLogPath;
    }

    void AssetPreviewReloader::PollCook(Context& ctx, AssetPreviewData& data)
    {
        const auto result = Platform::PollProcess(m_Attempt.Process);
        const auto elapsed = Clock::now() - m_Attempt.CookStartedAt;
        const auto& step = m_Attempt.Steps[m_Attempt.StepIndex];
        if (result.Status == Platform::ProcessPollStatus::Failed)
        {
            Platform::TerminateProcess(m_Attempt.Process);
            Fail("cook_poll_failed");
            return;
        }
        if (result.Status == Platform::ProcessPollStatus::Running)
        {
            // 停止要求は非同期。終了を確認するまで次の試行を始めない。
            if (!m_Attempt.bStopRequested && elapsed > std::chrono::minutes(10))
            {
                m_Attempt.bStopRequested = Platform::TerminateProcess(m_Attempt.Process);
            }
            return;
        }
        m_Attempt.Process.Reset();
        // 終了の確認が遅れた場合も、停止を要求していなければ終了コードに従う。
        if (m_Attempt.bStopRequested)
        {
            Fail("cook_timeout:" + step.Label);
            return;
        }
        if (result.ExitCode != 0)
        {
            Fail(C::StringBuilder("cook_exit:").Append(step.Label).AppendFormat(":%u", result.ExitCode).ToString());
            return;
        }
        if (++m_Attempt.StepIndex < m_Attempt.Steps.size())
        {
            SpawnStep();
            return;
        }

        C::VariableArray<String> manifests;
        manifests.reserve(m_Attempt.Steps.size());
        for (const auto& cookStep : m_Attempt.Steps)
        {
            manifests.push_back(cookStep.ManifestPath);
        }
        m_Attempt.ManifestPath = Platform::JoinPath(m_Attempt.Directory, "manifest.json");
        String reason;
        if (!MergeAssetPreviewAttemptManifests(manifests, m_Attempt.ManifestPath, reason))
        {
            Fail("manifest_merge_failed:" + reason);
            return;
        }

        const size_t index = m_Queue.front();
        auto& state = m_Assets[index].State;
        m_Statuses[index].LastCookMilliseconds = std::chrono::duration<double, std::milli>(elapsed).count();
        FinishAssetViewerCook(state, true);
        m_Statuses[index].Phase = state.Phase;
        BeginLoad(ctx, data);
    }

    void AssetPreviewReloader::BeginLoad(Context& ctx, AssetPreviewData& data)
    {
        const auto& manifest = m_Attempt.ManifestPath;
        if (m_Assets[m_Queue.front()].Source.bSkeletal)
        {
            String reason;
            if (!m_Skeletal.Begin(m_Attempt.Directory, manifest, m_Attempt.VersionedPath, reason))
            {
                Fail("load_failed:" + reason);
            }
            return;
        }

        AssetPreviewReloadModelResult model;
        if (!LoadAssetPreviewReloadModel(ctx.RenderResourcesRef, m_Attempt.Directory, manifest,
                                         m_Attempt.VersionedPath, model))
        {
            Fail("load_failed:" + model.Reason);
            return;
        }
        AssetPreviewReplacement replacement;
        replacement.Model = model.Model;
        replacement.MegaMesh = model.MegaMesh;
        replacement.Bounds = model.Bounds;
        replacement.LoadMilliseconds = model.LoadMilliseconds;
        Swap(ctx, data, std::move(replacement));
    }

    void AssetPreviewReloader::PollSkeletal(Context& ctx, AssetPreviewData& data)
    {
        AssetPreviewSkeletalResult skeletal;
        String reason;
        const auto result = m_Skeletal.Poll(skeletal, reason);
        if (result == AssetPreviewReloadSkeletalPoll::Pending)
        {
            return;
        }
        if (result != AssetPreviewReloadSkeletalPoll::Succeeded)
        {
            Fail(reason.empty() ? String("load_failed:no_request") : "load_failed:" + reason);
            return;
        }
        AssetPreviewReplacement replacement;
        const auto& asset = m_Assets[m_Queue.front()];
        if (!BuildAssetPreviewSkinMaterials(ctx, m_Attempt.ManifestPath, asset.Source.SkinSlots,
                                            replacement.SkinSlotMaterials, reason))
        {
            Fail("load_failed:" + reason);
            return;
        }
        replacement.Bounds = skeletal.BindBounds;
        replacement.LoadMilliseconds = skeletal.LoadMilliseconds;
        replacement.Skeletal = C::MakeShared<AssetPreviewSkeletalResult>(std::move(skeletal));
        Swap(ctx, data, std::move(replacement));
    }

    void AssetPreviewReloader::Swap(Context& ctx, AssetPreviewData& data, AssetPreviewReplacement&& replacement)
    {
        const size_t index = m_Queue.front();
        const auto& asset = m_Assets[index];
        replacement.Version = asset.State.CandidateVersion;
        String reason;
        // 焼き直しと読み込みの間にも回転や再生が進むので、差し替える直前の状態を渡す。
        const auto previousClips = CollectClipNames(data.m_Instances[index]);
        const auto carry = CaptureAssetPreviewCarryState(ctx, data, data.m_Instances[index]);
        if (!ReplaceAssetPreviewInstance(ctx, data, index, std::move(replacement), carry, reason))
        {
            Fail("swap_failed:" + reason);
            return;
        }

        FinishAttempt(true);
        ++m_SwapCount;
        m_LastSwappedIndex = index;
        auto& status = m_Statuses[index];
        status.LastFailureReason.clear();
        status.LastOutputTail.clear();
        status.LastWarning.clear();
        status.MissingClips.clear();
        const auto& instance = data.m_Instances[index];
        if (!previousClips.empty())
        {
            const auto currentClips = CollectClipNames(instance);
            // 新版にある名前と、すでに欠落として記録した名前を除き、旧版の順に残す。
            C::Set<String> seen(currentClips.begin(), currentClips.end());
            for (const auto& name : previousClips)
            {
                if (seen.insert(name).second)
                {
                    status.MissingClips.push_back(name);
                }
            }
            if (!status.MissingClips.empty())
            {
                status.LastWarning = "clips_missing";
            }
        }

        C::StringBuilder line(Keys::Reload);
        AppendAttempt(line, instance.Path, instance.Version);
        line.AppendFormat(" %s=%.3f %s=%.3f", Keys::CookMilliseconds, status.LastCookMilliseconds,
                          Keys::LoadMilliseconds, instance.LoadMilliseconds);
        AppendField(line, Keys::Source, asset.Source.SourcePath);
        LOG_INFO("%s", line.ToString().c_str());

        if (!status.LastWarning.empty())
        {
            LogReloadWarning(instance.Path, status);
        }

        AssetPreviewReportInput report;
        report.Path = instance.Path;
        report.Version = instance.Version;
        report.bSkeletal = instance.bSkeletal;
        report.MegaMesh = instance.MegaMesh;
        report.pSkeletal = instance.Skeletal.get();
        report.pSkinnedMesh = instance.bSkeletal ? instance.ResolveSkinnedMesh(ctx.WorldRef) : nullptr;
        report.LoadMilliseconds = instance.LoadMilliseconds;
        LogAssetPreviewAssetReport(ctx.RenderResourcesRef, report);
        LogAssetViewerResources(ctx.RenderResourcesRef, "reload", instance.Path, instance.Version);
    }

    void AssetPreviewReloader::Fail(const String& reason)
    {
        const size_t index = m_Queue.front();
        const auto& asset = m_Assets[index];
        auto& status = m_Statuses[index];
        status.LastFailureReason = reason;
        status.LastOutputTail.clear();
        C::VariableArray<uint8_t> bytes;
        if (!m_Attempt.LastLogPath.empty() && Platform::ReadFileBytes(m_Attempt.LastLogPath, bytes).bSuccess)
        {
            ExtractAssetViewerOutputTail(bytes, 20, 4096, status.LastOutputTail);
        }

        C::StringBuilder line(Keys::ReloadFailed);
        AppendAttempt(line, asset.Source.LogicalPath, asset.State.CandidateVersion);
        AppendField(line, Keys::Reason, reason);
        LOG_WARNING("%s", line.ToString().c_str());
        for (const auto& output : status.LastOutputTail)
        {
            C::StringBuilder detail(Keys::ReloadOutput);
            AppendField(detail, Keys::Path, asset.Source.LogicalPath);
            AppendField(detail, Keys::Line, output);
            LOG_WARNING("%s", detail.ToString().c_str());
        }
        FinishAttempt(false);
    }

    void AssetPreviewReloader::FinishAttempt(bool bSucceeded)
    {
        const size_t index = m_Queue.front();
        auto& state = m_Assets[index].State;
        const auto action = state.Phase == AssetViewerReloadPhase::Cooking
            ? FinishAssetViewerCook(state, false)
            : FinishAssetViewerLoad(state, bSucceeded);
        m_Statuses[index].Phase = state.Phase;
        m_Statuses[index].DisplayedVersion = state.DisplayedVersion;
        m_Attempt = {};
        m_Queue.pop_front();
        if (action == AssetViewerReloadAction::StartCook)
        {
            m_Queue.push_back(index);
        }
    }

    void AssetPreviewReloader::Shutdown()
    {
        if (m_Attempt.Process.IsValid())
        {
            Platform::TerminateProcess(m_Attempt.Process);
            m_Attempt.Process.Reset();
            const auto& asset = m_Assets[m_Queue.front()];
            C::StringBuilder line(Keys::ReloadCancelled);
            AppendAttempt(line, asset.Source.LogicalPath, asset.State.CandidateVersion);
            LOG_INFO("%s", line.ToString().c_str());
        }
        m_Skeletal.Shutdown();
        m_Watcher.Clear();
        m_Queue.clear();
        m_Attempt = {};
        m_Assets.clear();
        m_Statuses.clear();
        m_SessionRoot.clear();
        m_Executable.clear();
        m_DisabledReason.clear();
        m_bEnabled = false;
        m_bWatchReadyPending = false;
        m_SwapCount = 0;
    }
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

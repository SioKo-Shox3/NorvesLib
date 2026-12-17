// 確認ビューアで資産の変更を監視し、焼き直しから差し替えまでの進行と表示用の状態を管理する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Asset/FileChangeWatcher.h"
#include "Core/Public/Container/Deque.h"
#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Platform/PlatformProcess.h"
#include "GameModes/AssetPreview/AssetPreviewReloadSkeletal.h"
#include "GameModes/AssetPreview/AssetPreviewReloadSource.h"
#include "GameModes/AssetPreview/AssetViewerReloadPlan.h"

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::GameMode
{
    struct GameModeContext;
}

namespace Game::GameModes
{
    struct AssetPreviewData;
    struct AssetPreviewReplacement;

    struct AssetPreviewReloadStatus
    {
        bool bEnabled = false;
        NorvesLib::Core::Container::String DisabledReason;
        AssetViewerReloadPhase Phase = AssetViewerReloadPhase::Idle;
        uint32_t DisplayedVersion = 0;
        uint32_t AttemptCount = 0;
        double LastCookMilliseconds = -1.0;
        NorvesLib::Core::Container::String LastFailureReason;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> LastOutputTail;
        NorvesLib::Core::Container::String LastWarning;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> MissingClips;
    };

    /// GameThread 専用。配置後に監視を始め、モードを離れる前に停止する。
    class AssetPreviewReloader final
    {
    public:
        AssetPreviewReloader() = default;
        ~AssetPreviewReloader();
        AssetPreviewReloader(const AssetPreviewReloader&) = delete;
        AssetPreviewReloader& operator=(const AssetPreviewReloader&) = delete;

        void Start(NorvesLib::Core::GameMode::GameModeContext& ctx, AssetPreviewData& data);
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, AssetPreviewData& data);
        void Shutdown();

        bool IsEnabled() const { return m_bEnabled; }
        const NorvesLib::Core::Container::String& GetDisabledReason() const { return m_DisabledReason; }
        /// 配置済みの資産と同じ順序で、無効な資産の状態も返す。
        NorvesLib::Core::Container::Span<const AssetPreviewReloadStatus> GetStatuses() const { return m_Statuses; }
        uint64_t GetSwapCount() const { return m_SwapCount; }
        bool TryGetLastSwappedIndex(size_t& outIndex) const;

    private:
        using Clock = std::chrono::steady_clock;
        using Context = NorvesLib::Core::GameMode::GameModeContext;
        using String = NorvesLib::Core::Container::String;

        // 設定のパスは元のパスにそれぞれの接尾辞を付けて決まる。
        struct RootContents
        {
            String SourcePath;
            AssetPreviewFileContent Model;
            AssetPreviewFileContent ImportSettings;
            AssetPreviewFileContent BvhSettings;

            bool operator==(const RootContents&) const = default;
        };

        struct WatchedAsset
        {
            AssetPreviewReloadSource Source;
            String Name;
            // 監視先は試行の開始を待たずに切り替わるので、現在監視している元のパスを別に持つ。
            String WatchSourcePath;
            NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::WideString> WatchKeys;
            // 元ファイルを読み直す前に、比較の基準が確定するのを待つ監視先。
            NorvesLib::Core::Container::VariableArray<String> SettleWaitPaths;
            RootContents SettleWaitRoots;
            AssetViewerReloadState State;
            bool bWatchReadyLogged = false;

            void ClearSettleWait()
            {
                SettleWaitPaths.clear();
                SettleWaitRoots = {};
            }
        };

        struct Attempt
        {
            String Directory;
            String ManifestPath;
            String VersionedPath;
            NorvesLib::Core::Container::VariableArray<AssetPreviewCookStep> Steps;
            size_t StepIndex = 0;
            String LastLogPath;
            NorvesLib::Core::Platform::ProcessHandle Process;
            Clock::time_point CookStartedAt{};
            bool bStopRequested = false;
        };

        void AddWatchPaths(const AssetPreviewReloadSource& source);
        void LogWatchReady();
        void PollChanges();
        RootContents QueryRootContents(const String& sourcePath, bool bSkeletal) const;
        bool AreWatchPathsSettled(NorvesLib::Core::Container::Span<const String> paths) const;
        void DeferAttempt();
        void BeginAttempt();
        void SpawnStep();
        void PollCook(Context& ctx, AssetPreviewData& data);
        void BeginLoad(Context& ctx, AssetPreviewData& data);
        void PollSkeletal(Context& ctx, AssetPreviewData& data);
        void Swap(Context& ctx, AssetPreviewData& data, AssetPreviewReplacement&& replacement);
        void Fail(const String& reason);
        void FinishAttempt(bool bSucceeded);

        bool m_bEnabled = false;
        bool m_bWatchReadyPending = false;
        String m_DisabledReason;
        String m_Executable;
        String m_SessionRoot;
        Clock::time_point m_LastPoll{};
        NorvesLib::Core::Asset::FileChangeWatcher m_Watcher;
        NorvesLib::Core::Container::VariableArray<WatchedAsset> m_Assets;
        NorvesLib::Core::Container::VariableArray<AssetPreviewReloadStatus> m_Statuses;
        // 先頭の資産だけが処理中になる。完了するまで取り出さない。
        NorvesLib::Core::Container::Deque<size_t> m_Queue;
        Attempt m_Attempt;
        AssetPreviewReloadSkeletal m_Skeletal;
        uint64_t m_SwapCount = 0;
        size_t m_LastSwappedIndex = 0;
    };
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT

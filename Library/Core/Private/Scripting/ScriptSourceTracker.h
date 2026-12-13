#pragma once

#include "Asset/FileChangeWatcher.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Scripting
{
    using ScriptContentHash = uint64_t;

    enum class EScriptSourceReadResult
    {
        Success,
        InvalidPath,
        ReadFailed
    };

    enum class EScriptSourcePollResult
    {
        NotDue,
        NoChanges,
        Changes
    };

    struct ScriptSourceBindingView
    {
        uint32_t SlotIndex = ~uint32_t{0};
        uint32_t Generation = 0;
        Container::StringView ScriptPath;
        Container::StringView ScriptClassName;
    };

    struct ScriptSourceSnapshot
    {
        EScriptSourceReadResult Result = EScriptSourceReadResult::ReadFailed;
        Container::String RequestedPath;
        Container::String LogicalPath;
        Container::AnsiString Bytes;
        ScriptContentHash ContentHash = 0;
    };

    struct ScriptSourceChange
    {
        uint32_t SlotIndex = ~uint32_t{0};
        uint32_t Generation = 0;
        uint32_t SourceIndex = ~uint32_t{0};
        Container::String ScriptClassName;
    };

    struct ScriptSourcePollBatch
    {
        Container::VariableArray<ScriptSourceSnapshot> Sources;
        Container::VariableArray<ScriptSourceChange> Changes;
        uint64_t Fingerprint = 0;

        void Reset();
    };

    struct ScriptSourceApproval
    {
        uint32_t SlotIndex = ~uint32_t{0};
        uint32_t PreviousGeneration = 0;
        uint32_t Generation = 0;
        Container::String ApprovedPropertyPath;
        Container::String ApprovedClassName;
        Container::String ApprovedLogicalPath;
        ScriptContentHash ApprovedContentHash = 0;
    };

    /**
     * 開発用の Windows ビルドでは、同じ内容を 2 回続けて観測すると保存から 0.25〜0.5 秒で変更を検出する。
     * 監視が有効でも周期ごとにパスを解決し直し、リンク先が変わったら新しい実体を読み比べる。
     * 初回と変更通知時のほか、束縛の記録がないときやパス・クラス名が承認時と異なるときも読み比べる。
     * 読み出し失敗や内容の不一致が残る間は毎周期読み直す。監視が無効なら毎周期すべての束縛を調べる。
     */
    class ScriptSourceTracker final
    {
    public:
        static constexpr float PollIntervalSeconds = 0.25f;

        void Reset();
        EScriptSourceReadResult ReadSource(
            Container::StringView requestedPath,
            ScriptSourceSnapshot& outSnapshot) const;
        EScriptSourcePollResult Poll(
            float deltaSeconds,
            Container::Span<const ScriptSourceBindingView> bindings,
            ScriptSourcePollBatch& outBatch);
        void ReserveBindingCapacity(size_t requiredCapacity);
        void RegisterBinding(ScriptSourceApproval&& approval);
        void UnregisterBinding(uint32_t slotIndex, uint32_t generation);
        void RejectBatch(uint64_t fingerprint);
        [[nodiscard]] bool CanApproveBatch(
            Container::Span<const ScriptSourceApproval> approvals) const noexcept;
        void ApproveBatch(Container::Span<ScriptSourceApproval> approvals) noexcept;

    private:
        struct BindingRecord
        {
            ScriptSourceApproval Approved;
        };

        struct WatchedFile
        {
            Container::String PhysicalPath;
            Container::WideString Key;
            ScriptContentHash LastMatchedHash = 0;
            bool bChanged = false;
            bool bNeedsInitialRead = true;
            uint32_t SourceIndexThisPoll = ~uint32_t{0};
            bool bAllMatched = true;
        };

        static constexpr size_t InvalidPathIndex = ~size_t{0};

        struct ResolvedPath
        {
            Container::String RequestedPath;
            Container::String LogicalPath;
            size_t FileIndex = InvalidPathIndex;
            uint64_t LastPollSerial = 0; // 成否にかかわらず、最後にパスの解決を試みた周期。
        };

        size_t FindOrWatchPath(Container::StringView requestedPath);
        size_t ResolveWatchedFile(ResolvedPath& path);
        void PollWatchedFiles(double elapsedSeconds);

        Asset::FileChangeWatcher m_Watcher;
        Container::VariableArray<WatchedFile> m_WatchedFiles;
        Container::VariableArray<ResolvedPath> m_ResolvedPaths;
        Container::VariableArray<BindingRecord> m_Bindings;
        float m_AccumulatedSeconds = 0.0f;
        uint64_t m_PollSerial = 0;
        uint64_t m_LastRejectedFingerprint = 0;
        bool m_bHasRejectedFingerprint = false;
    };
} // 名前空間 NorvesLib::Core::Scripting

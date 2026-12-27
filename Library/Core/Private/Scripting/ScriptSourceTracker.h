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
     * 開発用の Windows ビルドでは、毎周期パスを解決し直し、リンク先が変わったら新しい実体を監視に加える。
     * 監視側は初回の観測を基準とし、以後は同じ内容を 2 回続けて観測すると変更を確定する。
     * 束縛のパス、クラス名、論理パスが承認時と同じなら、変更が落ち着くまで読まずに待つ。
     * このとき、ファイルの存在が確定し、ハッシュも承認時と一致すれば読み比べを省く。
     * 束縛の記録がない場合を含め、それ以外は直接読み比べる。監視が無効なら毎周期すべての束縛を読み比べる。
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

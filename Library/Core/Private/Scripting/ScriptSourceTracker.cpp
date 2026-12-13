#include "Scripting/ScriptSourceTracker.h"

#include "Asset/AssetPath.h"
#include "Engine/NorvesEngine.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Platform/RuntimePaths.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#ifdef _WIN32
#include <Windows.h>
#endif

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        template<typename T>
        void HashLittleEndian(Asset::ContentHasher& hasher, T value) noexcept
        {
            uint8_t bytes[sizeof(T)];
            for (size_t index = 0; index < sizeof(T); ++index)
            {
                bytes[index] = static_cast<uint8_t>(value >> (index * 8));
            }
            hasher.Update(bytes, sizeof(bytes));
        }

        void HashString(Asset::ContentHasher& hasher, Container::StringView value) noexcept
        {
            HashLittleEndian(hasher, static_cast<uint64_t>(value.size()));
            hasher.Update(value.data(), value.size());
        }

        bool SameRequestedPath(const Container::String& path, Container::StringView requestedPath) noexcept
        {
            return path.size() == requestedPath.size() &&
                (path.empty() || std::memcmp(path.data(), requestedPath.data(), path.size()) == 0);
        }

        bool HasRejectedSegment(Container::StringView path) noexcept
        {
            size_t segmentStart = 0;
            for (size_t index = 0; index <= path.size(); ++index)
            {
                if (index != path.size() && path[index] != '/' && path[index] != '\\')
                {
                    continue;
                }

                const size_t segmentLength = index - segmentStart;
                if (segmentLength == 2 && path[segmentStart] == '.' && path[segmentStart + 1] == '.')
                {
                    return true;
                }
                segmentStart = index + 1;
            }
            return false;
        }

        bool ResolveScriptPath(
            Container::StringView requestedPath,
            Container::String& outLogicalPath,
            std::filesystem::path& outPhysicalPath)
        {
            outLogicalPath.clear();
            outPhysicalPath.clear();
            if (requestedPath.empty() || HasRejectedSegment(requestedPath) ||
                requestedPath[0] == '/' || requestedPath[0] == '\\' ||
                (requestedPath.size() >= 2 &&
                    ((requestedPath[0] >= 'A' && requestedPath[0] <= 'Z') ||
                        (requestedPath[0] >= 'a' && requestedPath[0] <= 'z')) &&
                    requestedPath[1] == ':'))
            {
                return false;
            }

            // スクリプトは実行時の資産のルートの下だけから読む。ルートが決まらなければ読まない。
            const Container::String& assetRoot = GEngine.GetRuntimePaths().GetAssetRoot();
            if (assetRoot.empty())
            {
                return false;
            }

            Container::String requestedPathText;
            requestedPathText.append(requestedPath.data(), requestedPath.size());
            const Asset::AssetPath normalized = Asset::AssetPath::Normalize(
                requestedPathText.c_str(), assetRoot.c_str());
            if (!normalized.IsValid() || normalized.IsAbsolute() || !normalized.HasLogicalPath())
            {
                return false;
            }

            Container::WideString wideRoot;
            Container::WideString wideLogicalPath;
            if (!Platform::Utf8ToWide(assetRoot, wideRoot) ||
                !Platform::Utf8ToWide(normalized.GetLogicalPath(), wideLogicalPath))
            {
                return false;
            }

            std::error_code error;
            const std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(
                std::filesystem::path(wideRoot.c_str()), error);
            if (error)
            {
                return false;
            }

            const std::filesystem::path canonicalCandidate = std::filesystem::weakly_canonical(
                canonicalRoot / wideLogicalPath.c_str(), error);
            if (error)
            {
                return false;
            }

            std::filesystem::path::const_iterator rootIt = canonicalRoot.begin();
            std::filesystem::path::const_iterator candidateIt = canonicalCandidate.begin();
            while (rootIt != canonicalRoot.end())
            {
                if (candidateIt == canonicalCandidate.end() || *rootIt != *candidateIt)
                {
                    return false;
                }
                ++rootIt;
                ++candidateIt;
            }

            outLogicalPath = Container::String(normalized.GetLogicalPath().c_str());
            outPhysicalPath = canonicalCandidate;
            return true;
        }

        bool ReadBinaryFile(const std::filesystem::path& path, Container::AnsiString& outBytes)
        {
            outBytes.clear();
            Container::String utf8Path;
            if (!Platform::WideToUtf8(path.native().c_str(), path.native().size(), utf8Path))
            {
                return false;
            }

            Container::VariableArray<uint8_t> bytes;
            if (!Platform::ReadFileBytes(utf8Path, bytes).bSuccess)
            {
                return false;
            }

            if (!bytes.empty())
            {
                // 途中の NUL も含め、読み込んだバイト列をそのまま保存する。
                outBytes.append(bytes.size(), '\0');
                std::memcpy(&outBytes[0], bytes.data(), bytes.size());
            }
            return true;
        }
    }

    void ScriptSourcePollBatch::Reset()
    {
        Sources.clear();
        Changes.clear();
        Fingerprint = 0;
    }

    void ScriptSourceTracker::Reset()
    {
        m_Watcher.Clear();
        m_WatchedFiles.clear();
        m_ResolvedPaths.clear();
        m_Bindings.clear();
        m_AccumulatedSeconds = 0.0f;
        m_PollSerial = 0;
        m_LastRejectedFingerprint = 0;
        m_bHasRejectedFingerprint = false;
    }

    EScriptSourceReadResult ScriptSourceTracker::ReadSource(
        Container::StringView requestedPath,
        ScriptSourceSnapshot& outSnapshot) const
    {
        outSnapshot = {};
        outSnapshot.RequestedPath.append(requestedPath.data(), requestedPath.size());
        std::filesystem::path physicalPath;
        if (!ResolveScriptPath(requestedPath, outSnapshot.LogicalPath, physicalPath))
        {
            outSnapshot.Result = EScriptSourceReadResult::InvalidPath;
            return outSnapshot.Result;
        }

        if (!ReadBinaryFile(physicalPath, outSnapshot.Bytes))
        {
            outSnapshot.Result = EScriptSourceReadResult::ReadFailed;
            return outSnapshot.Result;
        }

        outSnapshot.ContentHash = Asset::ComputeContentHash(
            {reinterpret_cast<const uint8_t*>(outSnapshot.Bytes.data()), outSnapshot.Bytes.size()});
        outSnapshot.Result = EScriptSourceReadResult::Success;
        return outSnapshot.Result;
    }

    size_t ScriptSourceTracker::FindOrWatchPath(Container::StringView requestedPath)
    {
        size_t pathIndex = 0;
        while (pathIndex < m_ResolvedPaths.size() &&
            !SameRequestedPath(m_ResolvedPaths[pathIndex].RequestedPath, requestedPath))
        {
            ++pathIndex;
        }
        if (pathIndex == m_ResolvedPaths.size())
        {
            ResolvedPath path;
            path.RequestedPath.append(requestedPath.data(), requestedPath.size());
            m_ResolvedPaths.push_back(std::move(path));
        }

        ResolvedPath& path = m_ResolvedPaths[pathIndex];
        if (path.LastPollSerial != m_PollSerial)
        {
            path.FileIndex = ResolveWatchedFile(path);
            path.LastPollSerial = m_PollSerial;
        }
        // 解決や監視の登録に失敗した周期は、同じ要求パスの全束縛を直接読み比べる。
        return path.FileIndex == InvalidPathIndex ? InvalidPathIndex : pathIndex;
    }

    size_t ScriptSourceTracker::ResolveWatchedFile(ResolvedPath& path)
    {
        std::filesystem::path physicalPath;
        if (!ResolveScriptPath(path.RequestedPath, path.LogicalPath, physicalPath))
        {
            return InvalidPathIndex;
        }

        // 監視側と同じく、重複の判定だけで大文字小文字をそろえ、通知の照合には最初の表記を使う。
        Container::WideString key(physicalPath.native().c_str());
        std::replace(key.begin(), key.end(), L'\\', L'/');
#ifdef _WIN32
        CharUpperBuffW(key.begin(), static_cast<DWORD>(key.size()));
#endif
        if (path.FileIndex != InvalidPathIndex && m_WatchedFiles[path.FileIndex].Key == key)
        {
            return path.FileIndex;
        }

        size_t fileIndex = 0;
        while (fileIndex < m_WatchedFiles.size() && m_WatchedFiles[fileIndex].Key != key)
        {
            ++fileIndex;
        }
        if (fileIndex == m_WatchedFiles.size())
        {
            WatchedFile file;
            file.Key = std::move(key);
            if (!Platform::WideToUtf8(physicalPath.native().c_str(), physicalPath.native().size(), file.PhysicalPath))
            {
                return InvalidPathIndex;
            }
            std::replace(file.PhysicalPath.begin(), file.PhysicalPath.end(), '\\', '/');
            if (!m_Watcher.AddFile(file.PhysicalPath))
            {
                return InvalidPathIndex;
            }
            m_WatchedFiles.push_back(std::move(file));
        }
        // FileChangeWatcher は個別に解除できないため、古い監視先も残す。
        // 参照がなくなれば SourceIndexThisPoll が付かず、読み比べの結果に影響しない。
        m_WatchedFiles[fileIndex].bNeedsInitialRead = true;
        return fileIndex;
    }

    void ScriptSourceTracker::PollWatchedFiles(double elapsedSeconds)
    {
        Container::VariableArray<Asset::FileChangeEvent> events;
        m_Watcher.Poll(elapsedSeconds, events);
        for (WatchedFile& file : m_WatchedFiles)
        {
            file.SourceIndexThisPoll = ~uint32_t{0};
            file.bAllMatched = true;
            for (const Asset::FileChangeEvent& event : events)
            {
                if (event.Path == file.PhysicalPath)
                {
                    file.bChanged = true;
                    break;
                }
            }
        }
    }

    EScriptSourcePollResult ScriptSourceTracker::Poll(
        float deltaSeconds,
        Container::Span<const ScriptSourceBindingView> bindings,
        ScriptSourcePollBatch& outBatch)
    {
        outBatch.Reset();
        if (std::isfinite(deltaSeconds) && deltaSeconds > 0.0f)
        {
            m_AccumulatedSeconds += deltaSeconds;
        }
        if (m_AccumulatedSeconds < PollIntervalSeconds)
        {
            return EScriptSourcePollResult::NotDue;
        }
        const float elapsedSeconds = m_AccumulatedSeconds;
        m_AccumulatedSeconds = std::fmod(m_AccumulatedSeconds, PollIntervalSeconds);

        const bool bWatching = Asset::FileChangeWatcher::IsEnabled();
        Container::VariableArray<size_t> pathIndices;
        if (bWatching)
        {
            ++m_PollSerial;
            // 初回の読み比べより先に監視の基準を取る。登録で表が伸びるので番号だけ保持する。
            pathIndices.reserve(bindings.size());
            for (const ScriptSourceBindingView& binding : bindings)
            {
                pathIndices.push_back(FindOrWatchPath(binding.ScriptPath));
            }
            PollWatchedFiles(elapsedSeconds);
        }

        Asset::ContentHasher fingerprint;
        for (size_t index = 0; index < bindings.size(); ++index)
        {
            const ScriptSourceBindingView& binding = bindings[index];
            const BindingRecord* record = nullptr;
            for (const BindingRecord& candidate : m_Bindings)
            {
                if (candidate.Approved.SlotIndex == binding.SlotIndex &&
                    candidate.Approved.Generation == binding.Generation)
                {
                    record = &candidate;
                    break;
                }
            }

            const Container::StringView approvedPropertyPath = record != nullptr
                ? Container::StringView(record->Approved.ApprovedPropertyPath.data(),
                    record->Approved.ApprovedPropertyPath.size())
                : Container::StringView();
            const Container::StringView approvedClassName = record != nullptr
                ? Container::StringView(record->Approved.ApprovedClassName.data(),
                    record->Approved.ApprovedClassName.size())
                : Container::StringView();
            const bool bBindingChanged = record == nullptr ||
                approvedPropertyPath != binding.ScriptPath ||
                approvedClassName != binding.ScriptClassName;
            WatchedFile* file = nullptr;
            if (bWatching && pathIndices[index] != InvalidPathIndex)
            {
                const ResolvedPath& path = m_ResolvedPaths[pathIndices[index]];
                file = &m_WatchedFiles[path.FileIndex];
                // 別のパスから戻った束縛は、最後に一致した内容と承認時の内容が違えば再確認する。
                if (!bBindingChanged && !file->bChanged && !file->bNeedsInitialRead &&
                    record->Approved.ApprovedLogicalPath == path.LogicalPath &&
                    record->Approved.ApprovedContentHash == file->LastMatchedHash)
                {
                    continue;
                }
            }

            // 実際に読むときは、リンクの差し替えで資産のルートを外れていないかも確かめる。
            uint32_t sourceIndex = ~uint32_t{0};
            for (uint32_t i = 0; i < static_cast<uint32_t>(outBatch.Sources.size()); ++i)
            {
                const ScriptSourceSnapshot& source = outBatch.Sources[i];
                if (SameRequestedPath(source.RequestedPath, binding.ScriptPath))
                {
                    sourceIndex = i;
                    break;
                }
            }
            if (sourceIndex == ~uint32_t{0})
            {
                ScriptSourceSnapshot source;
                ReadSource(binding.ScriptPath, source);
                outBatch.Sources.push_back(std::move(source));
                sourceIndex = static_cast<uint32_t>(outBatch.Sources.size() - 1);
            }

            const ScriptSourceSnapshot& source = outBatch.Sources[sourceIndex];
            const bool bContentMatches = record != nullptr &&
                source.Result == EScriptSourceReadResult::Success &&
                record->Approved.ApprovedContentHash == source.ContentHash;
            if (file != nullptr)
            {
                file->SourceIndexThisPoll = sourceIndex;
                file->bAllMatched &= bContentMatches;
            }
            if (!bBindingChanged && bContentMatches && record->Approved.ApprovedLogicalPath == source.LogicalPath)
            {
                continue;
            }

            ScriptSourceChange change;
            change.SlotIndex = binding.SlotIndex;
            change.Generation = binding.Generation;
            change.SourceIndex = sourceIndex;
            change.ScriptClassName.append(binding.ScriptClassName.data(), binding.ScriptClassName.size());
            outBatch.Changes.push_back(std::move(change));

            HashLittleEndian(fingerprint, binding.SlotIndex);
            HashLittleEndian(fingerprint, binding.Generation);
            HashString(fingerprint, binding.ScriptPath);
            HashString(fingerprint, binding.ScriptClassName);
            const auto result = static_cast<uint8_t>(source.Result);
            fingerprint.Update(&result, sizeof(result));
            HashString(fingerprint, source.LogicalPath);
            HashLittleEndian(fingerprint, static_cast<uint64_t>(source.Bytes.size()));
            fingerprint.Update(source.Bytes.data(), source.Bytes.size());
        }

        if (bWatching)
        {
            // 共有する全束縛の比較が済むまで印を変えない。拒否後も一致するまで読み直す。
            for (WatchedFile& file : m_WatchedFiles)
            {
                if (file.SourceIndexThisPoll == ~uint32_t{0})
                {
                    continue;
                }
                if (!file.bAllMatched)
                {
                    file.bChanged = true;
                    continue;
                }
                file.LastMatchedHash = outBatch.Sources[file.SourceIndexThisPoll].ContentHash;
                file.bChanged = false;
                file.bNeedsInitialRead = false;
            }
        }

        if (outBatch.Changes.empty())
        {
            m_LastRejectedFingerprint = 0;
            m_bHasRejectedFingerprint = false;
            return EScriptSourcePollResult::NoChanges;
        }

        outBatch.Fingerprint = fingerprint.GetValue();
        if (m_bHasRejectedFingerprint && m_LastRejectedFingerprint == outBatch.Fingerprint)
        {
            outBatch.Changes.clear();
            return EScriptSourcePollResult::NoChanges;
        }
        return EScriptSourcePollResult::Changes;
    }

    void ScriptSourceTracker::ReserveBindingCapacity(size_t requiredCapacity)
    {
        m_Bindings.reserve(requiredCapacity);
    }

    void ScriptSourceTracker::RegisterBinding(ScriptSourceApproval&& approval)
    {
        BindingRecord candidate;
        candidate.Approved = std::move(approval);
        for (BindingRecord& record : m_Bindings)
        {
            if (record.Approved.SlotIndex == candidate.Approved.SlotIndex &&
                record.Approved.Generation == candidate.Approved.Generation)
            {
                record = std::move(candidate);
                return;
            }
        }
        m_Bindings.push_back(std::move(candidate));
    }

    void ScriptSourceTracker::UnregisterBinding(uint32_t slotIndex, uint32_t generation)
    {
        for (auto iterator = m_Bindings.begin(); iterator != m_Bindings.end(); ++iterator)
        {
            if (iterator->Approved.SlotIndex == slotIndex && iterator->Approved.Generation == generation)
            {
                m_Bindings.erase(iterator);
                return;
            }
        }
    }

    void ScriptSourceTracker::RejectBatch(uint64_t fingerprint)
    {
        m_LastRejectedFingerprint = fingerprint;
        m_bHasRejectedFingerprint = true;
    }

    bool ScriptSourceTracker::CanApproveBatch(Container::Span<const ScriptSourceApproval> approvals) const noexcept
    {
        for (size_t approvalIndex = 0; approvalIndex < approvals.size(); ++approvalIndex)
        {
            const ScriptSourceApproval& approval = approvals[approvalIndex];
            if (approval.ApprovedPropertyPath != approval.ApprovedLogicalPath)
            {
                return false;
            }

            for (size_t duplicateIndex = 0; duplicateIndex < approvalIndex; ++duplicateIndex)
            {
                if (approvals[duplicateIndex].SlotIndex == approval.SlotIndex &&
                    approvals[duplicateIndex].PreviousGeneration == approval.PreviousGeneration)
                {
                    return false;
                }
            }

            bool bFound = false;
            for (const BindingRecord& record : m_Bindings)
            {
                if (record.Approved.SlotIndex == approval.SlotIndex &&
                    record.Approved.Generation == approval.PreviousGeneration)
                {
                    bFound = true;
                    break;
                }
            }
            if (!bFound)
            {
                return false;
            }
        }
        return true;
    }

    void ScriptSourceTracker::ApproveBatch(Container::Span<ScriptSourceApproval> approvals) noexcept
    {
        for (ScriptSourceApproval& approval : approvals)
        {
            for (BindingRecord& record : m_Bindings)
            {
                if (record.Approved.SlotIndex == approval.SlotIndex &&
                    record.Approved.Generation == approval.PreviousGeneration)
                {
                    BindingRecord replacement;
                    replacement.Approved = std::move(approval);
                    record = std::move(replacement);
                    goto NextApproval;
                }
            }

            NORVES_LOG_ERROR("ScriptSourceTracker", "Approved binding was missing during tracker commit");
            std::abort();

        NextApproval:
            continue;
        }
    }
} // 名前空間 NorvesLib::Core::Scripting

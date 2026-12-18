// 手動セーブの主ファイルとバックアップを読み、進行を適用せずに一覧を作る。
#include "SaveSlotSummary.h"
#include "Platform/PlatformFile.h"
#include "Save/ProgressSaveData.h"
#include "Save/SaveContainer.h"
#include "Save/SaveMigration.h"
#include <cstdio>

namespace Game::UI
{
    namespace Container = NorvesLib::Core::Container;
    namespace CoreSave = NorvesLib::Core::Save;
    namespace Platform = NorvesLib::Core::Platform;

    namespace
    {
        enum class ECandidateState : uint8_t
        {
            Missing,
            Valid,
            Corrupt,
            NewerVersion,
            IoError
        };

        struct Candidate
        {
            ECandidateState State;
            uint64_t WriteCounter = 0;
            double PlaySeconds = 0.0;
            int64_t SavedAtUnix = 0;
        };

        Candidate ReadCandidate(const Container::String& path)
        {
            Container::VariableArray<uint8_t> bytes;
            const auto result = Platform::ReadFileBytes(path, bytes);
            if (!result.bSuccess)
            {
                return {result.Kind == Platform::FileErrorKind::NotFound ?
                    ECandidateState::Missing : ECandidateState::IoError};
            }

            CoreSave::SaveContainerInfo info;
            Container::Span<const uint8_t> payload;
            const auto status = CoreSave::DecodeSaveContainer(bytes, info, payload);
            if (status == CoreSave::SaveContainerStatus::UnsupportedContainerVersion)
            {
                // 未対応の版では info が空になるため、ハッシュ検証済みのヘッダから版を読む。
                uint32_t version = 0;
                for (size_t index = 0; index < 4; ++index)
                {
                    version |= static_cast<uint32_t>(bytes[4 + index]) << (index * 8);
                }
                if (version > CoreSave::SaveContainerVersion)
                {
                    return {ECandidateState::NewerVersion};
                }
            }
            if (status != CoreSave::SaveContainerStatus::Ok)
            {
                return {ECandidateState::Corrupt};
            }

            Game::Save::ProgressSaveData data;
            if (!Game::Save::FromJson(payload, data))
            {
                // FromJson は移行も行う。失敗したときだけ移行結果を調べ、新しい版と破損を区別する。
                Container::VariableArray<uint8_t> migrated;
                if (CoreSave::MigrateSavePayload(payload, migrated) == CoreSave::SaveMigrationResult::RejectedNewerVersion)
                {
                    return {ECandidateState::NewerVersion};
                }
                return {ECandidateState::Corrupt};
            }
            return {ECandidateState::Valid, info.WriteCounter, data.PlaySeconds, data.SavedAtUnix};
        }

        SaveSlotSummary ReadSlot(const Container::String& directory, uint32_t slot)
        {
            char name[32]{};
            std::snprintf(name, sizeof(name), "slot_%u.sav", slot);
            auto path = Platform::JoinPath(directory, name);
            const auto primary = ReadCandidate(path);
            path.append(".bak");
            const auto backup = ReadCandidate(path);

            // LoadSlot の CheckCandidates と同じく、新しい版、入出力エラーの順に確認してから候補を選ぶ。
            if (primary.State == ECandidateState::NewerVersion || backup.State == ECandidateState::NewerVersion)
            {
                return {slot, ESaveSlotState::NewerVersion};
            }
            if (primary.State == ECandidateState::IoError || backup.State == ECandidateState::IoError)
            {
                return {slot, ESaveSlotState::Unreadable};
            }

            const bool bPrimaryValid = primary.State == ECandidateState::Valid;
            const bool bBackupValid = backup.State == ECandidateState::Valid;
            if (bPrimaryValid || bBackupValid)
            {
                const auto& selected = bPrimaryValid && (!bBackupValid || primary.WriteCounter >= backup.WriteCounter)
                    ? primary : backup;
                return {slot, ESaveSlotState::Used, selected.PlaySeconds, selected.SavedAtUnix};
            }
            if (primary.State == ECandidateState::Missing && backup.State == ECandidateState::Missing)
            {
                return {slot, ESaveSlotState::Empty};
            }
            // 両方が壊れていても、手動セーブの一覧では自動保存に切り替えず、読み取り不能とする。
            return {slot, ESaveSlotState::Unreadable};
        }
    } // namespace

    bool ReadSaveSlotSummaries(const Container::String& directory, uint32_t firstSlot, uint32_t count,
                               Container::VariableArray<SaveSlotSummary>& out)
    {
        out.clear();
        if (directory.empty() || (count != 0 && count - 1 > UINT32_MAX - firstSlot))
        {
            return false;
        }

        out.reserve(count);
        for (uint32_t offset = 0; offset < count; ++offset)
        {
            out.push_back(ReadSlot(directory, firstSlot + offset));
        }
        return true;
    }
} // namespace Game::UI

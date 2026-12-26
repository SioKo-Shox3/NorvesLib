// 手動セーブの主ファイルとバックアップを読み、進行を適用せずに一覧を作る。
#include "SaveSlotSummary.h"
#include "Platform/PlatformFile.h"
#include "Save/ProgressSaveData.h"
#include "Save/SaveContainer.h"
#include "Save/SaveMigration.h"
#include "Session/GameSession.h"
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
            Container::VariableArray<uint8_t> Payload;
        };

        // ロードと同じく、コンテナと版の移行結果で候補を判定する。進行データの各項目は選択後に読む。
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

            Candidate candidate{};
            const auto migration = CoreSave::MigrateSavePayload(payload, candidate.Payload);
            if (migration == CoreSave::SaveMigrationResult::RejectedNewerVersion)
            {
                return {ECandidateState::NewerVersion};
            }
            if (migration == CoreSave::SaveMigrationResult::Invalid)
            {
                return {ECandidateState::Corrupt};
            }
            candidate.State = ECandidateState::Valid;
            candidate.WriteCounter = info.WriteCounter;
            return candidate;
        }

        SaveSlotSummary ReadSlot(const Container::String& directory, uint32_t slot,
                                 const CoreSave::GameStateStore& store)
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
                // 両方が有効なら、バックアップの書き込み番号が主ファイルより大きいときだけそちらを選ぶ。
                const auto& selected = bBackupValid && (!bPrimaryValid || backup.WriteCounter > primary.WriteCounter)
                    ? backup : primary;
                Game::Save::ProgressSaveData data;
                if (!Game::Save::FromJson(selected.Payload, data) ||
                    !Game::Session::CanApplyProgressSaveData(data, store))
                {
                    // 選んだ進行データを読めないか、今のゲームに適用できない場合は、別の候補に切り替えず Unreadable とする。
                    return {slot, ESaveSlotState::Unreadable};
                }
                return {slot, ESaveSlotState::Used, data.PlaySeconds, data.SavedAtUnix};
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
                               const CoreSave::GameStateStore& store, Container::VariableArray<SaveSlotSummary>& out)
    {
        out.clear();
        if (directory.empty() || (count != 0 && count - 1 > UINT32_MAX - firstSlot))
        {
            return false;
        }

        out.reserve(count);
        for (uint32_t offset = 0; offset < count; ++offset)
        {
            out.push_back(ReadSlot(directory, firstSlot + offset, store));
        }
        return true;
    }
} // namespace Game::UI

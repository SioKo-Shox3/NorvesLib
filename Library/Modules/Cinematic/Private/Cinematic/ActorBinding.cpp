// カットシーンで使うアクターの状態を保存し、終了理由に応じて返却する。
#include "Cinematic/ActorBinding.h"

#include "Logging/LogMacros.h"

namespace NorvesLib::Modules::Cinematic
{
    void ActorBinding::Resolve(ICutsceneHost& host, const Timeline& timeline)
    {
        Reset();
        m_Entries.reserve(timeline.Actors.size());
        for (const TimelineActor& actor : timeline.Actors)
        {
            Entry& entry = m_Entries.emplace_back();
            entry.Source = actor.Source;
            entry.OnEnd = actor.OnEnd;
            entry.Name = actor.Name;
            entry.Handle = host.ResolveActor(actor);
            if (!entry.Handle.IsValid())
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_ACTOR unresolved=1 name=%s アクターを解決できませんでした。", entry.Name.c_str());
            }
        }
    }

    void ActorBinding::BorrowAll(ICutsceneHost& host)
    {
        for (size_t i = 0; i < m_Entries.size(); ++i)
        {
            Entry& entry = m_Entries[i];
            if (!entry.Handle.IsValid() || entry.bBorrowed || entry.OwnerIndex >= 0)
            {
                continue;
            }
            for (size_t j = 0; j < i; ++j)
            {
                const Entry& owner = m_Entries[j];
                if (owner.bBorrowed && owner.Handle == entry.Handle)
                {
                    entry.OwnerIndex = static_cast<int32_t>(j);
                    NORVES_LOG_WARNING("Cinematic", "CUTSCENE_ACTOR shared_handle=1 name=%s owner=%s on_end_differs=%d 同じアクターの借用を共有し、返却には先の名前の終了設定を使います。",
                                       entry.Name.c_str(), owner.Name.c_str(), entry.OnEnd != owner.OnEnd);
                    break;
                }
            }
            if (entry.OwnerIndex >= 0)
            {
                continue;
            }
            if (!host.CaptureActorState(entry.Handle, entry.Saved))
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_ACTOR capture_failed=1 name=%s 借用前の状態を保存できませんでした。", entry.Name.c_str());
                if (entry.Source == TimelineActorSource::Spawn)
                {
                    host.DestroyActor(entry.Handle);
                    NORVES_LOG_WARNING("Cinematic", "CUTSCENE_ACTOR destroyed_spawn=1 name=%s 状態を保存できなかった生成アクターの破棄を要求しました。", entry.Name.c_str());
                }
                entry.Handle = {};
                continue;
            }
            entry.bBorrowed = true;
            if (entry.Saved.BodyType != CutsceneBodyType::None && entry.Saved.BodyType != CutsceneBodyType::Kinematic)
            {
                host.SetActorBodyType(entry.Handle, CutsceneBodyType::Kinematic);
            }
        }
    }

    bool ActorBinding::Entry::CheckBorrowedActor(ICutsceneHost& host)
    {
        if (bBorrowed && !host.IsActorAlive(Handle))
        {
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_ACTOR lost=1 name=%s 借用中のアクターがワールドに存在しないか、破棄を予約されています。", Name.c_str());
            Handle = {};
            bBorrowed = false;
        }
        return bBorrowed;
    }

    void ActorBinding::ValidateLiveness(ICutsceneHost& host)
    {
        for (Entry& entry : m_Entries)
        {
            entry.CheckBorrowedActor(host);
        }
    }

    void ActorBinding::RestoreBorrowed(ICutsceneHost& host)
    {
        for (Entry& entry : m_Entries)
        {
            if (!entry.CheckBorrowedActor(host))
            {
                continue;
            }

            host.RestoreActorState(entry.Handle, entry.Saved, CutsceneRestoreMask::Transform | CutsceneRestoreMask::Visibility);
        }
    }

    void ActorBinding::ReturnAll(ICutsceneHost& host, CutsceneEndReason reason)
    {
        for (Entry& entry : m_Entries)
        {
            if (!entry.CheckBorrowedActor(host))
            {
                continue;
            }

            if (reason == CutsceneEndReason::Aborted)
            {
                if (entry.Source == TimelineActorSource::Spawn)
                {
                    host.DestroyActor(entry.Handle);
                }
                else
                {
                    host.RestoreActorState(entry.Handle, entry.Saved, CutsceneRestoreMask::All);
                }
            }
            else if (entry.OnEnd == TimelineActorOnEnd::Destroy)
            {
                host.DestroyActor(entry.Handle);
            }
            else
            {
                host.RestoreActorState(entry.Handle, entry.Saved, GetCutsceneRestoreMask(entry.OnEnd));
                if (entry.OnEnd == TimelineActorOnEnd::Hide)
                {
                    host.HideActor(entry.Handle);
                }
            }
            entry.bBorrowed = false;
        }
        Reset();
    }

    CutsceneActorHandle ActorBinding::GetUsableHandle(int32_t actorIndex) const
    {
        if (actorIndex < 0 || static_cast<size_t>(actorIndex) >= m_Entries.size())
        {
            return {};
        }
        const Entry& entry = m_Entries[static_cast<size_t>(actorIndex)];
        const Entry& owner = entry.OwnerIndex >= 0 ? m_Entries[static_cast<size_t>(entry.OwnerIndex)] : entry;
        return owner.bBorrowed ? owner.Handle : CutsceneActorHandle{};
    }

    size_t ActorBinding::GetActorCount() const
    {
        return m_Entries.size();
    }

    bool ActorBinding::HasBorrowedActors() const
    {
        for (const Entry& entry : m_Entries)
        {
            if (entry.bBorrowed)
            {
                return true;
            }
        }
        return false;
    }

    void ActorBinding::Reset()
    {
        m_Entries.clear();
    }
} // namespace NorvesLib::Modules::Cinematic

// アクターの論理名を解決し、カットシーンの通知とスキップ時刻を扱う。
#include "GameCutsceneBridge.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Game::Cutscene
{
    using NorvesLib::Core::Container::String;
    using NorvesLib::Modules::Cinematic::CutsceneDispatchContext;
    using NorvesLib::Modules::Cinematic::CutsceneEndReason;
    using NorvesLib::Modules::Cinematic::TimelineEvent;

    CutsceneActorBorrows::State* CutsceneActorBorrows::Find(uint64_t objectId, uint64_t serial)
    {
        // 別のホストが消した記録と、同じ ObjectId で新たに作られた記録を区別する。
        const auto it = m_Entries.find(objectId);
        return it != m_Entries.end() && it->second.Serial == serial ? &it->second : nullptr;
    }

    bool GameCutsceneBridge::RegisterActor(const String& logicalName, uint64_t objectId)
    {
        if (logicalName.empty() || objectId == 0)
        {
            return false;
        }

        const auto found = std::ranges::find(m_Actors, logicalName, &ActorRegistration::LogicalName);
        if (found != m_Actors.end())
        {
            found->ObjectId = objectId;
        }
        else
        {
            m_Actors.push_back({logicalName, objectId});
        }
        return true;
    }

    void GameCutsceneBridge::UnregisterActor(const String& logicalName)
    {
        const auto found = std::ranges::find(m_Actors, logicalName, &ActorRegistration::LogicalName);
        if (found != m_Actors.end())
        {
            m_Actors.erase(found);
        }
    }

    void GameCutsceneBridge::ClearActors()
    {
        m_Actors.clear();
    }

    bool GameCutsceneBridge::TryFindActor(const String& logicalName, uint64_t& outObjectId) const
    {
        const auto found = std::ranges::find(m_Actors, logicalName, &ActorRegistration::LogicalName);
        if (found == m_Actors.end())
        {
            return false;
        }
        outObjectId = found->ObjectId;
        return true;
    }

    void GameCutsceneBridge::CollectActorNames(NorvesLib::Core::Container::VariableArray<String>& outNames) const
    {
        outNames.clear();
        outNames.reserve(m_Actors.size());
        for (const auto& actor : m_Actors)
        {
            outNames.push_back(actor.LogicalName);
        }
    }

    CutsceneActorBorrows& GameCutsceneBridge::GetActorBorrows()
    {
        return m_ActorBorrows;
    }

    CutsceneAnimationBorrows& GameCutsceneBridge::GetAnimationBorrows()
    {
        return m_AnimationBorrows;
    }

    CutsceneEnvironmentScopes& GameCutsceneBridge::GetEnvironmentScopes()
    {
        return m_EnvironmentScopes;
    }

    CutsceneVideoOwnership& GameCutsceneBridge::GetVideoOwnership()
    {
        return m_VideoOwnership;
    }

    void GameCutsceneBridge::SetEventHandler(EventHandler handler)
    {
        m_EventHandler = std::move(handler);
    }

    void GameCutsceneBridge::SetEndHandler(EndHandler handler)
    {
        m_EndHandler = std::move(handler);
    }

    void GameCutsceneBridge::SetPauseHandler(PauseHandler handler)
    {
        m_PauseHandler = std::move(handler);
    }

    void GameCutsceneBridge::NotifyEvent(const TimelineEvent& event, const CutsceneDispatchContext& context) const
    {
        m_EventHandler.InvokeIfBound(event, context);
    }

    void GameCutsceneBridge::NotifyEnded(CutsceneEndReason reason) const
    {
        m_EndHandler.InvokeIfBound(reason);
    }

    void GameCutsceneBridge::NotifyPauseChanged(bool bPaused) const
    {
        m_PauseHandler.InvokeIfBound(bPaused);
    }

    void GameCutsceneBridge::SetSkipAtSeconds(double seconds)
    {
        m_SkipAtSeconds = seconds;
    }

    double GameCutsceneBridge::GetSkipAtSeconds() const
    {
        return m_SkipAtSeconds;
    }

    bool GameCutsceneBridge::ShouldSkip(double elapsedSeconds) const
    {
        return std::isfinite(m_SkipAtSeconds) && m_SkipAtSeconds >= 0.0 &&
               std::isfinite(elapsedSeconds) && elapsedSeconds >= m_SkipAtSeconds;
    }

#if NORVES_BUILD_DEVELOPMENT
    CutsceneSequenceDriver& GameCutsceneBridge::GetSequenceDriver()
    {
        return m_SequenceDriver;
    }

    const CutsceneSequenceDriver& GameCutsceneBridge::GetSequenceDriver() const
    {
        return m_SequenceDriver;
    }
#endif
} // namespace Game::Cutscene

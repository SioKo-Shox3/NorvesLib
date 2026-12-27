/// 選択と確認の後、暗転、スナップロード、移動、描画待ち、必要な時刻更新、明転を順に進める。
/// CharacterBodyComponent::Teleport の適用は次の物理ステップなので、ポーズ中は完了を待てない。
/// 先にポーズ中のスナップロードを済ませ、移動要求を受理したら黒のままポーズを外す。
/// 移動と時刻更新の後に描画が落ち着くまでの待ちを、実時間と描画済みフレーム数で管理する。
#include "FastTravelController.h"
#include "FastTravelRegistry.h"
#include "IFastTravelCondition.h"
#include "IFastTravelHost.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace Game::FastTravel
{
    using NorvesLib::Core::Engine::EPauseReason;

    namespace
    {
        /// 空と重複を除き、登録順を保って末尾に加える。
        template<typename T>
        bool AddUnique(Container::VariableArray<T*>& entries, T* entry)
        {
            if (!entry || std::ranges::find(entries, entry) != entries.end())
            {
                return false;
            }
            entries.push_back(entry);
            return true;
        }

        /// 登録済みの要素を一つ外す。
        template<typename T>
        bool RemoveEntry(Container::VariableArray<T*>& entries, T* entry)
        {
            const auto found = std::ranges::find(entries, entry);
            if (found == entries.end())
            {
                return false;
            }
            entries.erase(found);
            return true;
        }

        /// 時間切れの警告に使う黒待ちの状態名を返す。
        const char* BlackStateName(EFastTravelState state)
        {
            switch (state)
            {
            case EFastTravelState::Loading:     return "Loading";
            case EFastTravelState::Teleporting: return "Teleporting";
            case EFastTravelState::Settling:    return "Settling";
            case EFastTravelState::TimeSkip:    return "TimeSkip";
            default:                            return "Unknown";
            }
        }

        /// 経過時間を暗転または明転の進み具合に換算する。
        double FadeProgress(double elapsed, float duration)
        {
            return duration > 0.0f ? (std::min)(1.0, elapsed / duration) : 1.0;
        }
    }

    FastTravelController::FastTravelController(IFastTravelHost& host, const FastTravelRegistry& registry,
                                               const FastTravelSettings& settings)
        : m_Host(host), m_Registry(registry), m_Settings(settings)
    {
    }

    FastTravelController::~FastTravelController()
    {
        Shutdown();
    }

    bool FastTravelController::SetSettings(const FastTravelSettings& settings)
    {
        if (m_State != EFastTravelState::Idle)
        {
            return false;
        }
        m_Settings = settings;
        return true;
    }

    bool FastTravelController::AddCondition(const IFastTravelCondition* pCondition)
    {
        return AddUnique(m_Conditions, pCondition);
    }

    bool FastTravelController::RemoveCondition(const IFastTravelCondition* pCondition)
    {
        return RemoveEntry(m_Conditions, pCondition);
    }

    bool FastTravelController::AddTeleportListener(ITeleportListener* pListener)
    {
        return AddUnique(m_Listeners, pListener);
    }

    bool FastTravelController::RemoveTeleportListener(ITeleportListener* pListener)
    {
        return RemoveEntry(m_Listeners, pListener);
    }

    FastTravelPermission FastTravelController::CanFastTravel() const
    {
        if (IsTravelling())
        {
            return {false, FastTravelReasonKeys::Busy};
        }
        for (const auto* condition : m_Conditions)
        {
            auto reason = condition->GetBlockReasonKey();
            if (!reason.empty())
            {
                return {false, std::move(reason)};
            }
        }
        return {};
    }

    FastTravelPermission FastTravelController::CanFastTravelTo(const Container::String& nodeId) const
    {
        const auto permission = CanFastTravel();
        if (!permission.bAllowed)
        {
            return permission;
        }
        if (!m_Registry.FindNode(nodeId))
        {
            return {false, FastTravelReasonKeys::UnknownNode};
        }
        if (!m_Registry.IsReached(nodeId))
        {
            return {false, FastTravelReasonKeys::NotReached};
        }
        return {};
    }

    bool FastTravelController::OpenSelection()
    {
        if (m_State != EFastTravelState::Idle)
        {
            return false;
        }
        m_State = EFastTravelState::Selecting;
        return true;
    }

    FastTravelPermission FastTravelController::SelectDestination(const Container::String& nodeId)
    {
        if (m_State != EFastTravelState::Selecting)
        {
            return {false, FastTravelReasonKeys::Busy};
        }
        const auto permission = CanFastTravelTo(nodeId);
        if (permission.bAllowed)
        {
            m_Event.NodeId = nodeId;
            m_State = EFastTravelState::Confirming;
        }
        return permission;
    }

    FastTravelPermission FastTravelController::Confirm()
    {
        if (m_State != EFastTravelState::Confirming)
        {
            return {false, FastTravelReasonKeys::Busy};
        }
        const auto permission = CanFastTravelTo(m_Event.NodeId);
        if (!permission.bAllowed)
        {
            m_Event.NodeId.clear();
            m_State = EFastTravelState::Selecting;
            return permission;
        }

        // 旅行中にノードの登録が変わっても、確定済みの到着位置と到着処理を使う。
        const auto& node = *m_Registry.FindNode(m_Event.NodeId);
        m_Event.Position = node.Position;
        m_Event.YawDegrees = node.YawDegrees;
        m_Event.bApplied = false;
        m_AdvanceTimeMinutes = node.AdvanceTimeMinutes;
        m_bAutoSaveOnArrival = node.bAutoSaveOnArrival;
        m_Result = {};
        m_Result.NodeId = m_Event.NodeId;
        m_FadeElapsed = 0.0;
        m_State = EFastTravelState::FadingOut;
        m_bPauseHeld = true;
        m_Host.PushPause(EPauseReason::Loading);
        SetFadeAlpha(0.0f);
        return permission;
    }

    bool FastTravelController::Cancel()
    {
        if (m_State != EFastTravelState::Selecting && m_State != EFastTravelState::Confirming)
        {
            return false;
        }
        EnterIdle();
        return true;
    }

    void FastTravelController::SetFadeAlpha(float alpha)
    {
        m_FadeAlpha = alpha;
        m_Host.SetFadeAlpha(alpha);
    }

    void FastTravelController::ReleasePause()
    {
        if (m_bPauseHeld)
        {
            m_bPauseHeld = false;
            m_Host.PopPause(EPauseReason::Loading);
        }
    }

    void FastTravelController::BeginTeleport()
    {
        if (!NotifyBeforeTeleport())
        {
            return;
        }
        if (!m_Host.RequestTeleport(m_Event.Position, m_Event.YawDegrees))
        {
            NORVES_LOG_WARNING("FastTravel", reinterpret_cast<const char*>(u8"FAST_TRAVEL_TELEPORT_REJECTED node=%s: テレポート要求が拒否された"),
                               m_Event.NodeId.c_str());
            BeginFadeIn();
            return;
        }
        m_State = EFastTravelState::Teleporting;
        ReleasePause();
    }

    bool FastTravelController::NotifyBeforeTeleport()
    {
        auto listeners = m_Listeners;
        m_bNotifying = true;
        for (auto* listener : listeners)
        {
            listener->OnBeforeTeleport(m_Event);
        }
        m_AwaitingAfter = std::move(listeners);
        return FinishNotification();
    }

    bool FastTravelController::NotifyAfterTeleport(bool bApplied)
    {
        if (m_AwaitingAfter.empty())
        {
            return true;
        }
        auto listeners = std::move(m_AwaitingAfter);
        m_Event.bApplied = bApplied;
        m_bNotifying = true;
        for (auto* listener : listeners)
        {
            listener->OnAfterTeleport(m_Event);
        }
        return FinishNotification();
    }

    bool FastTravelController::FinishNotification()
    {
        m_bNotifying = false;
        if (m_bShutdownPending)
        {
            m_bShutdownPending = false;
            Shutdown();
            return false;
        }
        return true;
    }

    void FastTravelController::ResolvePendingTeleport()
    {
        if (m_State == EFastTravelState::Teleporting && m_Result.Outcome == EFastTravelOutcome::None)
        {
            if (m_Host.ResolveTeleport())
            {
                RecordArrival();
            }
            else
            {
                m_Result.Outcome = EFastTravelOutcome::Aborted;
            }
        }
    }

    void FastTravelController::RecordArrival()
    {
        m_AppliedFrame = m_Host.GetRenderedFrameCount();
        m_Result.Outcome = EFastTravelOutcome::Arrived;
    }

    void FastTravelController::FinishBlack()
    {
        if (m_Result.Outcome == EFastTravelOutcome::Arrived)
        {
            m_Result.HoldFrames = m_Host.GetRenderedFrameCount() - m_AppliedFrame;
        }
        else
        {
            m_Result.Outcome = EFastTravelOutcome::Aborted;
        }
    }

    void FastTravelController::BeginFadeIn()
    {
        ReleasePause();
        if (!NotifyAfterTeleport(false))
        {
            return;
        }
        FinishBlack();
        m_FadeElapsed = 0.0;
        m_State = EFastTravelState::FadingIn;
    }

    void FastTravelController::EnterIdle()
    {
        m_Event.NodeId.clear();
        m_State = EFastTravelState::Idle;
    }

    void FastTravelController::HandleTimeout()
    {
        NORVES_LOG_WARNING("FastTravel", reinterpret_cast<const char*>(u8"FAST_TRAVEL_TIMEOUT node=%s state=%s waited=%.2f: 待ちが上限に達したので暗転を解く"),
                           m_Event.NodeId.c_str(), BlackStateName(m_State), m_Result.BlackSeconds);
        m_Result.bTimedOut = true;
        if (m_State == EFastTravelState::Loading)
        {
            m_Host.CancelSnapLoad();
        }
        if (m_State == EFastTravelState::Teleporting)
        {
            ResolvePendingTeleport();
            if (m_Result.Outcome == EFastTravelOutcome::Arrived && !NotifyAfterTeleport(true))
            {
                return;
            }
        }
        if (m_Result.Outcome == EFastTravelOutcome::Arrived && m_State != EFastTravelState::TimeSkip && m_AdvanceTimeMinutes > 0.0)
        {
            m_Host.AdvanceTime(m_AdvanceTimeMinutes);
        }
        BeginFadeIn();
    }

    void FastTravelController::Update(float realDeltaSeconds)
    {
        if (m_bNotifying)
        {
            return;
        }
        const double dt = std::isfinite(realDeltaSeconds) && realDeltaSeconds > 0.0f ? realDeltaSeconds : 0.0;
        if (m_State >= EFastTravelState::Loading && m_State <= EFastTravelState::TimeSkip)
        {
            m_Result.BlackSeconds += dt;
            if (m_Result.BlackSeconds >= m_Settings.TimeoutSeconds)
            {
                HandleTimeout();
                return;
            }
        }

        switch (m_State)
        {
        case EFastTravelState::Idle:
        case EFastTravelState::Selecting:
        case EFastTravelState::Confirming:
            return;

        case EFastTravelState::FadingOut:
            m_FadeElapsed += dt;
            SetFadeAlpha(static_cast<float>(FadeProgress(m_FadeElapsed, m_Settings.FadeOutSeconds)));
            if (m_FadeAlpha == 1.0f)
            {
                if (m_Host.RequestSnapLoad(m_Event.Position))
                {
                    m_State = EFastTravelState::Loading;
                }
                else
                {
                    NORVES_LOG_WARNING("FastTravel", reinterpret_cast<const char*>(u8"FAST_TRAVEL_SNAP_FAILED node=%s: スナップロード要求が拒否された"),
                                       m_Event.NodeId.c_str());
                    BeginFadeIn();
                }
            }
            return;

        case EFastTravelState::Loading:
            switch (m_Host.GetSnapLoadStatus())
            {
            case EFastTravelSnapStatus::Pending:
                break;
            case EFastTravelSnapStatus::Ready:
                if (!m_Host.HasPendingAsyncAssets())
                {
                    BeginTeleport();
                }
                break;
            case EFastTravelSnapStatus::Failed:
                NORVES_LOG_WARNING("FastTravel", reinterpret_cast<const char*>(u8"FAST_TRAVEL_SNAP_FAILED node=%s: スナップロードに失敗した"),
                                   m_Event.NodeId.c_str());
                BeginFadeIn();
                break;
            }
            return;

        case EFastTravelState::Teleporting:
            if (m_Host.IsTeleportApplied())
            {
                RecordArrival();
                if (!NotifyAfterTeleport(true))
                {
                    return;
                }
                m_State = EFastTravelState::Settling;
            }
            return;

        case EFastTravelState::Settling:
            if (m_Host.GetRenderedFrameCount() - m_AppliedFrame >= m_Settings.SettleFrames
                && m_Result.BlackSeconds >= m_Settings.MinBlackSeconds)
            {
                if (m_AdvanceTimeMinutes > 0.0)
                {
                    m_State = EFastTravelState::TimeSkip;
                    m_Host.AdvanceTime(m_AdvanceTimeMinutes);
                    m_TimeSkipFrame = m_Host.GetRenderedFrameCount();
                }
                else
                {
                    BeginFadeIn();
                }
            }
            return;

        case EFastTravelState::TimeSkip:
            if (m_Host.GetRenderedFrameCount() - m_TimeSkipFrame >= m_Settings.SettleFrames)
            {
                BeginFadeIn();
            }
            return;

        case EFastTravelState::FadingIn:
            m_FadeElapsed += dt;
            SetFadeAlpha(static_cast<float>(1.0 - FadeProgress(m_FadeElapsed, m_Settings.FadeInSeconds)));
            if (m_FadeAlpha == 0.0f)
            {
                if (m_Result.Outcome == EFastTravelOutcome::Arrived && m_bAutoSaveOnArrival)
                {
                    m_Host.RequestAutosave(m_Settings.AutosaveReason.empty() ? "fast_travel" : m_Settings.AutosaveReason);
                }
                m_LastResult = m_Result;
                EnterIdle();
            }
            return;
        }
    }

    void FastTravelController::Shutdown()
    {
        if (m_bShuttingDown)
        {
            return;
        }
        if (m_bNotifying)
        {
            m_bShutdownPending = true;
            return;
        }
        if (!IsTravelling())
        {
            Cancel();
            return;
        }
        m_bShuttingDown = true;
        if (m_State == EFastTravelState::Loading)
        {
            m_Host.CancelSnapLoad();
        }
        ResolvePendingTeleport();
        ReleasePause();
        NotifyAfterTeleport(m_Result.Outcome == EFastTravelOutcome::Arrived);
        if (m_State != EFastTravelState::FadingIn)
        {
            FinishBlack();
        }
        SetFadeAlpha(0.0f);
        m_LastResult = m_Result;
        EnterIdle();
        m_bShuttingDown = false;
    }
}

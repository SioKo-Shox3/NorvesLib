// サブルーチンの寿命に合わせてカットシーンを開始、更新、中断する。
#include "Cinematic/CutsceneSubRoutine.h"

#include "Logging/LogMacros.h"
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    CutsceneSubRoutine::CutsceneSubRoutine(Timeline timeline, Core::Container::TUniquePtr<ICutsceneHost> host,
                                           const CutscenePlayerSettings& settings)
        : m_Host(std::move(host))
        , m_Player(settings)
        , m_Timeline(std::move(timeline))
    {
    }

    CutsceneSubRoutine::~CutsceneSubRoutine() = default;

    void CutsceneSubRoutine::Enter(Core::GameMode::GameModeContext&)
    {
        if (Core::Container::IsNull(m_Host))
        {
            m_bStartFailed = true;
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SUB_ROUTINE missing_host=1 ホストが無いためカットシーンを開始できません。");
            return;
        }
        if (m_bStarted)
        {
            return;
        }

        // Play に渡したタイムラインは戻らないため、開始を試みるのは一度だけ。
        m_bStarted = true;
        if (!m_Player.Play(std::move(m_Timeline), *m_Host))
        {
            m_bStartFailed = true;
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_SUB_ROUTINE play_failed=1 カットシーンを開始できませんでした。");
        }
    }

    void CutsceneSubRoutine::Tick(Core::GameMode::GameModeContext&, float deltaTime)
    {
        if (m_Player.IsActive())
        {
            m_Player.Tick(deltaTime);
            if (m_Player.IsActive() && m_Host)
            {
                m_Host->OnFrameEnd();
            }
        }
    }

    void CutsceneSubRoutine::Leave(Core::GameMode::GameModeContext&)
    {
        if (m_Player.IsActive())
        {
            m_Player.Abort();
        }
    }

    bool CutsceneSubRoutine::IsFinished() const
    {
        return m_bStartFailed || m_Player.IsEnded();
    }

    CutscenePlayer& CutsceneSubRoutine::GetPlayer()
    {
        return m_Player;
    }

    const CutscenePlayer& CutsceneSubRoutine::GetPlayer() const
    {
        return m_Player;
    }
} // namespace NorvesLib::Modules::Cinematic

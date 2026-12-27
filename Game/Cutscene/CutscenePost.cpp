// ショットにプロファイルを重ねてから、トラックの露出補正を加える。
#include "CutscenePost.h"

#include "Cinematic/ICinematicModule.h"
#include "Cinematic/TimelineEvaluator.h"
#include "Logging/LogMacros.h"
#include "Module/ModuleRegistry.h"
#include "Rendering/PostProcessProfile.h"
#include <algorithm>
#include <cmath>

namespace Game::Cutscene
{
    using namespace NorvesLib::Modules::Cinematic;
    using namespace NorvesLib::Core::Rendering;

    void CutscenePost::Update(const Timeline& timeline, const EvaluatedPost& post)
    {
        m_bHasExposureCompensation = post.bHasExposureCompensation;
        m_ExposureCompensation = post.ExposureCompensation;
        m_ProfileName.clear();
        if (post.ProfileTrackIndex >= 0 && static_cast<size_t>(post.ProfileTrackIndex) < timeline.Tracks.size())
        {
            m_ProfileName = timeline.Tracks[post.ProfileTrackIndex].Post.Profile;
        }
    }

    void CutscenePost::Decorate(CameraShotState& inOutState)
    {
        if (!m_bHasExposureCompensation && m_ProfileName.empty())
        {
            return;
        }

        auto& shot = inOutState.Post;
        const bool hadOverride = inOutState.bOverridePost;
        if (!hadOverride)
        {
            shot = {};
            shot.OverrideMask = PostProcessFields::None;
        }
        inOutState.bOverridePost = true;

        PostProcessProfile profile;
        if (TryResolveProfile(profile))
        {
            if (hadOverride)
            {
                shot.Settings = PostProcessSettings::LerpMasked(shot.Settings, profile.Settings, 1.0f, profile.OverrideMask);
                shot.OverrideMask |= profile.OverrideMask;
            }
            else
            {
                shot = profile;
            }
        }

        if (m_bHasExposureCompensation)
        {
            auto& bias = shot.Settings.Grade.ExposureBias;
            const float base = (shot.OverrideMask & PostProcessFields::ExposureBias) != 0 ? bias : 0.0f;
            const float adjusted = base + m_ExposureCompensation;
            bias = std::isnan(adjusted) ? 0.0f : std::clamp(adjusted, -8.0f, 8.0f);
            shot.OverrideMask |= PostProcessFields::ExposureBias;
        }
    }

    bool CutscenePost::TryResolveProfile(PostProcessProfile& outProfile)
    {
        if (m_ProfileName.empty())
        {
            return false;
        }
        auto* module = FindCinematicModule(NorvesLib::Core::Module::GetModuleRegistry());
        if (!module)
        {
            return false;
        }
        if (module->GetPostProcessLayers().TryGetProfile(m_ProfileName, outProfile))
        {
            return true;
        }

#if NORVES_ENABLE_LOGGING
        // 初回の Poll は同期読み込みなので、ここでは既に成否が確定している。
        if (std::find(m_WarnedProfiles.begin(), m_WarnedProfiles.end(), m_ProfileName) == m_WarnedProfiles.end())
        {
            m_WarnedProfiles.push_back(m_ProfileName);
            NORVES_LOG_WARNING("Cutscene", "CUTSCENE_HOST stage=post_profile_failed name=%s プロファイルを読み込めませんでした。",
                               m_ProfileName.c_str());
        }
#endif
        return false;
    }

    void CutscenePost::Reset()
    {
        m_bHasExposureCompensation = false;
        m_ExposureCompensation = 0.0f;
        m_ProfileName.clear();
#if NORVES_ENABLE_LOGGING
        m_WarnedProfiles.clear();
#endif
    }
}

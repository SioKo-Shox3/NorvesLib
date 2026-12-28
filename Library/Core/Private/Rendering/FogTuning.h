// RenderingCoordinator.cpp 専用。霧の歩と雲の影の調整値を GameThread で管理する。
#pragma once

#include "Debug/TuningRegistry.h"
#include "Engine/Engine.h"
#include "Engine/NorvesEngine.h"
#include "Rendering/RenderingCoordinator.h"

namespace NorvesLib::Core::Rendering
{
    struct RenderingCoordinator::FogTuning
    {
        Debug::TuningGroup* Group = nullptr;
        bool bStepsOverride = false;
        bool bExponentialSteps = false;
        float ExponentialStepRatio = 0.0f;
        float ScatteringCutoffMeters = 0.0f;
        bool bPixelJitter = false;
        bool bTemporalJitter = false;

        bool bCloudShadowOverride = false;
        bool bCloudShadowEnabled = false;
        float CloudShadowExtentMeters = 0.0f;
        bool bCloudShadowOnGround = false;
    };

    void RenderingCoordinator::SyncFogTuning()
    {
        if (!m_FogTuning)
        {
            return;
        }
        auto& tuning = *m_FogTuning;
        if (!tuning.bStepsOverride)
        {
            tuning.bExponentialSteps = m_VolumetricFog.StepDistribution == VolumetricFogStepDistribution::Exponential;
            tuning.ExponentialStepRatio = m_VolumetricFog.ExponentialStepRatio;
            tuning.ScatteringCutoffMeters = m_VolumetricFog.ScatteringCutoffMeters;
            tuning.bPixelJitter = m_VolumetricFog.bPixelJitter;
            tuning.bTemporalJitter = m_VolumetricFog.bTemporalJitter;
        }
        if (!tuning.bCloudShadowOverride)
        {
            tuning.bCloudShadowEnabled = m_CloudShadow.bEnabled;
            tuning.CloudShadowExtentMeters = m_CloudShadow.MaskExtentMeters;
            tuning.bCloudShadowOnGround = m_CloudShadow.bApplyToGroundDirect;
        }
    }

    void RenderingCoordinator::RegisterFogTuning()
    {
        if (!Engine::GEngine || m_FogTuning)
        {
            return;
        }
        auto& registry = Engine::GEngine->GetTuningRegistry();
        if (registry.FindGroup("fog"))
        {
            return;
        }

        // Game の初期化より先に登録するため、最初のグループなら起動時に決まった資産の場所を使う。
        if (registry.GetGroupCount() == 0 && &Engine::GEngine->GetRenderWorld().GetRenderingCoordinator() == this)
        {
            registry.SetDirectory(NorvesLib::Core::GEngine.GetRuntimePaths().ResolveAssetPath("Assets/Tuning"));
        }
        auto* group = registry.RegisterGroup("fog");
        if (!group)
        {
            return;
        }

        m_FogTuning = Container::MakeUnique<FogTuning>();
        auto& tuning = *m_FogTuning;
        tuning.Group = group;
        SyncFogTuning();

        group->SetLabel("霧の歩と雲の影");
        group->Bool("stepsOverride", &tuning.bStepsOverride, "霧の歩を上書きする");
        group->Bool("exponentialSteps", &tuning.bExponentialSteps, "手前の歩を細かくする");
        group->Float("exponentialStepRatio", &tuning.ExponentialStepRatio, 1.0f, 2.0f, "倍", "次の歩の長さの倍率");
        group->Float("scatteringCutoffMeters", &tuning.ScatteringCutoffMeters, 0.0f, 10000.0f, "m",
                     "影を含めて散乱を計算する距離（0で上限なし）");
        group->Bool("pixelJitter", &tuning.bPixelJitter, "画素ごとに歩の開始位置をずらす");
        group->Bool("temporalJitter", &tuning.bTemporalJitter, "フレームごとに歩の開始位置をずらす");

        group->Bool("cloudShadowOverride", &tuning.bCloudShadowOverride, "雲の影を上書きする");
        group->Bool("cloudShadowEnabled", &tuning.bCloudShadowEnabled, "雲の影を有効にする");
        group->Float("cloudShadowExtentMeters", &tuning.CloudShadowExtentMeters, 100.0f, 200000.0f, "m",
                     "雲の影を計算する範囲の一辺");
        group->Bool("cloudShadowOnGround", &tuning.bCloudShadowOnGround, "地面の太陽にも掛ける");
        group->SetChangedHandler([this]
        {
            SyncFogTuning();
            return true;
        });
    }

    void RenderingCoordinator::UnregisterFogTuning()
    {
        if (!m_FogTuning)
        {
            return;
        }
        if (Engine::GEngine)
        {
            Engine::GEngine->GetTuningRegistry().UnregisterGroup(m_FogTuning->Group);
        }
        m_FogTuning.reset();
    }
}

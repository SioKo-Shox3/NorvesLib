#include "AIScentSmokeMode.h"

#include "AI/IAIModule.h"
#include "AI/Scent/ScentTrailBuilder.h"
#include "Component/CameraComponent.h"
#include "Component/DirectionalLightComponent.h"
#include "Component/MeshComponent.h"
#include "Debug/CapturedFramePng.h"
#include "Engine/Engine.h"
#include "GameMode/GameModeContext.h"
#include "GameMode/GameModeScope.h"
#include "Gameplay/Scent/ScentSniffComponent.h"
#include "Logging/LogMacros.h"
#include "Math/QuaternionUtils.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderWorld.h"
#include "Rendering/ScentTrailRenderData.h"
#include "Resource/MeshResource.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Core::Rendering;
    using Gameplay::Scent::ScentSniffComponent;
    namespace AI = NorvesLib::Modules::AI;
    namespace M = NorvesLib::Math;

    namespace
    {
        using namespace NorvesLib::Core::literals;
        constexpr MeshDataHandle BoxMesh{"AIScentSmoke.Box"_id.GetHash()};
        const AI::ScentControlPoint ControlPoints[] = {
            {{-17, 0, -2}, 1}, {{-9, 0, 1}, 1}, {{0, 0, 3}, 1}, {{9, 0, 0}, 1}, {{17, 0, -2}, 1}
        };
        constexpr float StartDistance = 9.0f;
        constexpr float WalkSpeed = 1.5f;
        constexpr float TrackerHeight = .7f;
        constexpr double SniffAt = 1.0;
        constexpr double Timeout = 20.0;
        constexpr float CaptureHoldSeconds = 2.0f;
        constexpr double CaptureWaitSeconds = 30.0;
        constexpr uint32_t ClearGraceFrames = 3;

        Entity* SpawnBox(GameModeContext& ctx, const M::Vector3& size, const M::Vector3& color)
        {
            MaterialCreateData info;
            info.DebugName = "AIScentSmoke";
            info.BaseColor[0] = color.x;
            info.BaseColor[1] = color.y;
            info.BaseColor[2] = color.z;
            info.Metallic = 0;
            info.Roughness = .8f;
            info.bTwoSided = true;
            const auto material = ctx.RenderResourcesRef.Materials().Create(info);
            if (!material)
                return nullptr;
            ctx.ScopeRef.TrackMaterial(material);
            auto* entity = ctx.ScopeRef.SpawnObject<Entity>();
            auto* mesh = entity ? ctx.WorldRef.CreateComponent<Component::MeshComponent>(entity) : nullptr;
            if (!mesh)
                return nullptr;
            mesh->SetMeshHandle(BoxMesh);
            mesh->SetMaterial(0, material);
            entity->SetScale(size);
            return entity;
        }

        void PlaceTracker(Entity& tracker, const M::PolylinePath& path, float distance)
        {
            tracker.SetPosition(path.Evaluate(distance) + M::Vector3(0, TrackerHeight * .5f, 0));
            // 従来の描画のヨーを保つため、箱の局所 +Z を経路の接線の鏡写し（X 成分だけ反転）にする。
            tracker.SetRotation(M::QuaternionUtils::Conjugate(
                M::QuaternionUtils::LookRotation(path.GetTangent(distance), M::Vector3::UnitY)));
        }

        bool CreateCourse(GameModeContext& ctx, const M::PolylinePath& path, AIScentSmokeData& data)
        {
            auto box = MeshResource::CreateBox();
            if (!box || !ctx.RenderResourcesRef.Meshes().Register(BoxMesh, box->GetVertexData().data(),
                    box->GetVertexData().size(), box->GetIndexData().data(), box->GetIndexCount()))
                return false;
            ctx.ScopeRef.TrackMesh(BoxMesh);
            auto* ground = SpawnBox(ctx, {58, 1, 44}, {.32f, .36f, .30f});
            auto* tracker = SpawnBox(ctx, {.55f, TrackerHeight, 1.15f}, {.86f, .42f, .12f});
            if (!ground || !tracker || !ctx.WorldRef.CreateComponent<ScentSniffComponent>(tracker))
                return false;
            ground->SetPosition({0, -.5f, 0});
            PlaceTracker(*tracker, path, StartDistance);
            data.TrackerId = tracker->GetObjectId();
            return true;
        }

        bool CreateView(GameModeContext& ctx, CameraProxy& proxy)
        {
            auto* eye = ctx.ScopeRef.SpawnObject<Entity>();
            auto* sun = ctx.ScopeRef.SpawnObject<Entity>();
            if (!eye || !sun)
                return false;
            auto* camera = ctx.WorldRef.CreateComponent<Component::CameraComponent>(eye);
            auto* light = ctx.WorldRef.CreateComponent<Component::DirectionalLightComponent>(sun);
            if (!camera || !light)
                return false;
            const M::Vector3 position{0, 25, -19};
            const M::Vector3 target{0, 0, 0};
            eye->SetPosition(position);
            eye->SetRotation(M::QuaternionUtils::LookRotation(target - position, M::Vector3::UnitY));
            camera->SetActiveCamera(true);
            camera->SetFieldOfView(60);
            camera->SetAperture(16);
            camera->SetShutterSpeed(.01f);
            camera->SetISO(100);
            sun->SetRotation(M::QuaternionUtils::LookRotation(M::Vector3(-.4f, -1, -.3f), M::Vector3::UnitY));
            light->SetIntensity(60000);
            ctx.WorldRef.UpdateWorldTransforms();
            if (!camera->BuildCameraProxy(proxy))
                return false;
            ctx.EngineRef.GetRenderWorld().SetMainCamera(proxy);
            return true;
        }

        struct CapturePixel
        {
            uint32_t X, Y;
        };

        bool ProjectSample(const M::Matrix4x4& viewProjection, const M::Vector3& point,
                           uint32_t width, uint32_t height, CapturePixel& pixel)
        {
            const auto clip = viewProjection * M::Vector4(point, 1.0f);
            if (!(clip.w > 0.0f && clip.z >= 0.0f && clip.z <= clip.w))
                return false;
            // デバイスの射影行列は Y 反転済み。画像の左上がクリップ座標の (-1, -1) に当たる。
            const double x = (static_cast<double>(clip.x) / clip.w * .5 + .5) * width;
            const double y = (static_cast<double>(clip.y) / clip.w * .5 + .5) * height;
            if (!(x >= 2.0 && x < width - 2.0 && y >= 2.0 && y < height - 2.0))
                return false;
            pixel = {static_cast<uint32_t>(x), static_cast<uint32_t>(y)};
            return true;
        }

        // scent_trail.frag と同じ 256 区間の破線を使う。
        float HashUnit(uint32_t value)
        {
            const uint32_t state = value * 747796405u + 2891336453u;
            const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
            return static_cast<float>(((word >> 22u) ^ word) >> 8u) / 16777216.0f;
        }

        struct DashInterval
        {
            float Start, End;
        };

        DashInterval GetDashInterval(float floorAlong)
        {
            const auto cell = static_cast<uint32_t>(floorAlong - 256.0f * std::floor(floorAlong / 256.0f));
            const float position = HashUnit(cell);
            const float length = HashUnit(cell ^ 0x68bc21ebu);
            const float start = 0.05f * (1.0f - position) + 0.23f * position;
            const float span = 0.38f * (1.0f - length) + 0.68f * length;
            return {start, start + span};
        }

        float SmoothStep(float lo, float hi, float x)
        {
            const float t = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }

        float DashMask(float arcLength, float flowOffset)
        {
            const float along = arcLength - flowOffset;
            const float floorAlong = std::floor(along);
            const auto [start, end] = GetDashInterval(floorAlong);
            const float phase = along - floorAlong;
            return SmoothStep(start, start + 0.06f, phase) * (1.0f - SmoothStep(end - 0.06f, end, phase));
        }

        bool PlaceCapturePoints(AIScentSmokeData& data, float sBand)
        {
            const auto& display = data.CaptureDisplay;
            for (uint32_t i = 0; i < display.SegmentCount; ++i)
            {
                const auto& segment = display.Segments[i];
                if (segment.S0 == segment.S1 || sBand < (std::min)(segment.S0, segment.S1) ||
                    sBand > (std::max)(segment.S0, segment.S1))
                    continue;

                const M::Vector3 p0{segment.P0[0], segment.P0[1], segment.P0[2]};
                const M::Vector3 p1{segment.P1[0], segment.P1[1], segment.P1[2]};
                const auto dir = p1 - p0;
                if (dir.x == 0.0f && dir.z == 0.0f)
                    continue;
                const float t = (sBand - segment.S0) / (segment.S1 - segment.S0);
                data.BandPoint = p0 + dir * t;
                const auto lateral = M::Vector3::Cross(M::Vector3::UnitY, dir).Normalized();
                data.ReferencePoint = data.BandPoint + lateral * (2.0f * display.BandWidth);
                return true;
            }
            return false;
        }

        const char* PollCapture(RenderWorld& render, AIScentSmokeData& data)
        {
            CapturedFrame frame;
            if (!render.TryConsumeCapturedFrame(frame))
                return data.Elapsed - data.CaptureRequestTime >= CaptureWaitSeconds ? "capture" : nullptr;
            if (frame.RequestId != data.CaptureRequestId || !frame.IsSuccess() || !frame.Width || !frame.Height)
                return "capture";

            if (!std::isfinite(frame.GameTotalTime))
                return "capture_dash";
            const float flowSpeed = data.CaptureDisplay.FlowSpeed;
            float gameTime = 0.0f;
            if (flowSpeed != 0.0f)
            {
                const double period = 256.0 / std::abs(static_cast<double>(flowSpeed));
                gameTime = static_cast<float>(std::fmod(frame.GameTotalTime, period));
            }
            const float flowOffset = flowSpeed * gameTime;
            const float floorAlong = std::floor(data.CaptureTargetS - flowOffset);
            const auto [start, end] = GetDashInterval(floorAlong);
            const float sBand = floorAlong + 0.5f * (start + end) + flowOffset;
            const float dash = DashMask(sBand, flowOffset);
            if (dash < 0.999f)
                return "capture_dash";
            if (!PlaceCapturePoints(data, sBand))
                return "capture_window";

            const auto device = render.GetRenderingCoordinator().GetDevice();
            if (!device)
                return "capture";
            const float aspect = static_cast<float>(frame.Width) / static_cast<float>(frame.Height);
            const auto view = CameraViewConstants::BuildForDevice(data.Camera, aspect, device.get());
            CapturePixel band{}, reference{};
            if (!ProjectSample(view.ViewProjectionMatrix, data.BandPoint, frame.Width, frame.Height, band) ||
                !ProjectSample(view.ViewProjectionMatrix, data.ReferencePoint, frame.Width, frame.Height, reference))
                return "capture_point_offscreen";
            Container::String writtenPath;
            if (!Game::Debug::SaveCapturedFrameImage(frame, data.CapturePath, &writtenPath))
                return "capture";
            data.CaptureSaved = true;
            NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent stage=capture path=%s band=%u,%u reference=%u,%u size=%ux%u band_s=%.3f game_time=%.3f dash=%.3f",
                            writtenPath.c_str(), band.X, band.Y, reference.X, reference.Y, frame.Width, frame.Height,
                            sBand, frame.GameTotalTime, dash);
            return nullptr;
        }

        void Fail(GameModeContext& ctx, AIScentSmokeData& data, const char* reason)
        {
            data.Finished = true;
            NORVES_LOG_ERROR("AIScentSmoke", "AI_SMOKE mode=scent result=fail reason=%s", reason);
            ctx.EngineRef.RequestExit(1);
        }

        AIScentSmokeData::SmokeResult ObserveSmoke(GameModeContext& ctx, AIScentSmokeData& data)
        {
            if (data.Elapsed >= Timeout)
                return {true, "timeout"};
            auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
            const auto* trail = ai ? ai->GetScentTrails().FindTrail(data.TrailId) : nullptr;
            auto* tracker = ctx.WorldRef.FindEntityByObjectId(data.TrackerId);
            auto* sniff = tracker ? tracker->GetComponent<ScentSniffComponent>() : nullptr;
            if (!trail || !sniff)
            {
                return {true, "setup"};
            }
            const float trackerDistance = StartDistance + WalkSpeed * static_cast<float>(data.Elapsed);
            PlaceTracker(*tracker, trail->Path, trackerDistance);
            if (data.SniffStartTime < 0)
            {
                if (data.Elapsed < SniffAt)
                    return {};
                if (!sniff->RequestSniff())
                {
                    return {true, "sniff_start"};
                }
                data.SniffStartTime = data.Elapsed;
#if NORVES_BUILD_DEVELOPMENT
                data.DrawsAtSniffStart = ai->GetScentTrailRecordedDraws();
#endif
                NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent stage=sniff_start time=%.3f", data.SniffStartTime);
            }

            ScentTrailRenderData display;
            const bool visible = ai->GetActiveScentDisplay(display);
            const auto& state = sniff->GetSniffState();
            if (state.IsSniffing() && visible && display.SegmentCount > 0)
            {
                data.MaxSegments = (std::max)(data.MaxSegments, display.SegmentCount);
                const auto& p = display.Segments[0].P0;
                const M::Vector2 head{p[0], p[2]};
                if (!data.SawDisplay)
                {
                    data.FirstWindowHead = head;
                    data.SawDisplay = true;
                }
                data.MaxWindowShift = (std::max)(data.MaxWindowShift, (head - data.FirstWindowHead).Length());
            }
            if (!data.CapturePath.empty() && data.CaptureRequestId == 0 &&
                state.GetPhase() == AI::EScentSniffPhase::Hold && state.GetPhaseElapsed() >= CaptureHoldSeconds)
            {
                if (!visible || display.SegmentCount == 0)
                {
                    return {true, "capture"};
                }
                float sMin = display.Segments[0].S0;
                float sMax = sMin;
                for (uint32_t i = 0; i < display.SegmentCount; ++i)
                {
                    const auto& segment = display.Segments[i];
                    sMin = (std::min)(sMin, (std::min)(segment.S0, segment.S1));
                    sMax = (std::max)(sMax, (std::max)(segment.S0, segment.S1));
                }
                if (sMax - sMin < 3.0f)
                    return {true, "capture_window"};
                data.CaptureTargetS = std::clamp(trackerDistance + 3.0f, sMin + 1.5f, sMax - 1.5f);
                data.CaptureDisplay = display;
                FrameCaptureRequest request;
                request.SourceKind = FrameCaptureSourceKind::BackBuffer;
                const auto result = ctx.EngineRef.GetRenderWorld().RequestFrameCapture(request);
                if (!result.IsAccepted())
                {
                    return {true, "capture"};
                }
                data.CaptureRequestId = result.RequestId;
                data.CaptureRequestTime = data.Elapsed;
            }
            if (!state.IsCoolingDown() && data.CooldownFrames == 0)
                return {};

            // 表示は直近の LateTick の結果なので、再入力待ちへの遷移後も数フレーム観測する。
            ++data.CooldownFrames;
            if (visible)
            {
                if (data.CooldownFrames >= ClearGraceFrames)
                    return {true, "not_cleared"};
                return {};
            }
            if (data.MaxSegments < 2)
            {
                return {true, "segments"};
            }
            if (data.MaxWindowShift < 1.0f)
            {
                return {true, "window_shift"};
            }
            if (!data.CapturePath.empty() && data.CaptureRequestId == 0)
                return {true, "capture"};
#if NORVES_BUILD_DEVELOPMENT
            const uint64_t recordedDraws = ai->GetScentTrailRecordedDraws();
            if (recordedDraws <= data.DrawsAtSniffStart)
                return {true, "not_drawn"};
            data.DrawsDuringSniff = recordedDraws - data.DrawsAtSniffStart;
#endif
            return {true};
        }
    }

    GameModeEnterResult AIScentSmokeRoutine::Enter(GameModeContext& ctx, AIScentSmokeData& data)
    {
        auto* ai = AI::FindAIModule(Module::GetModuleRegistry());
        AI::ScentTrail trail;
        if (!ai || !AI::BuildScentTrailFromControlPoints(ControlPoints, nullptr, {}, trail) ||
            !CreateCourse(ctx, trail.Path, data) || !CreateView(ctx, data.Camera))
        {
            Fail(ctx, data, "setup");
            return GameModeEnterResult::Failed;
        }
        // 全点を平地の表面に置いた手置きの痕跡で、移動する作成元は持たない。
        trail.bSnapped = true;
        trail.SourceObjectId = 0;
        trail.StrengthFalloff.StartFactor = 1.0f;
        const auto pointCount = trail.Path.GetPointCount();
        data.TrailId = ai->GetScentTrails().AddTrail(std::move(trail));
        if (data.TrailId == AI::kInvalidScentTrailId)
        {
            Fail(ctx, data, "trail");
            return GameModeEnterResult::Failed;
        }
        if (data.FogDensity > 0.0f)
        {
            auto& render = ctx.EngineRef.GetRenderWorld();
            data.PreviousFog = render.GetRenderingCoordinator().GetVolumetricFogParameters();
            auto fog = data.PreviousFog;
            fog.bEnabled = true;
            fog.DensityAtBaseHeight = data.FogDensity;
            render.SetVolumetricFogParameters(fog);
            NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent stage=ready trail_points=%u fog=%.9g", pointCount,
                            render.GetRenderingCoordinator().GetVolumetricFogParameters().DensityAtBaseHeight);
        }
        else
        {
            NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent stage=ready trail_points=%u fog=default", pointCount);
        }
        return GameModeEnterResult::Succeeded;
    }

    void AIScentSmokeRoutine::Tick(GameModeContext& ctx, AIScentSmokeData& data, float dt)
    {
        if (data.Finished)
            return;
        data.Elapsed += dt;
        // 嗅ぎ終わりの判定をその時点で確定し、撮影の読み戻しには独立した期限を使う。
        if (!data.Result.Complete)
            data.Result = ObserveSmoke(ctx, data);
        if (data.CaptureRequestId != 0 && !data.CaptureSaved)
        {
            if (const char* error = PollCapture(ctx.EngineRef.GetRenderWorld(), data))
            {
                Fail(ctx, data, error);
                return;
            }
            if (!data.CaptureSaved)
                return;
        }
        if (!data.Result.Complete)
            return;
        if (data.Result.Failure)
        {
            Fail(ctx, data, data.Result.Failure);
            return;
        }
        data.Finished = true;
#if NORVES_BUILD_DEVELOPMENT
        NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent result=pass time=%.3f segments_max=%u window_shift=%.3f cleared=1 draws=%llu",
                        data.Elapsed, data.MaxSegments, data.MaxWindowShift, static_cast<unsigned long long>(data.DrawsDuringSniff));
#else
        NORVES_LOG_INFO("AIScentSmoke", "AI_SMOKE mode=scent result=pass time=%.3f segments_max=%u window_shift=%.3f cleared=1",
                        data.Elapsed, data.MaxSegments, data.MaxWindowShift);
#endif
        ctx.EngineRef.RequestExit(0);
    }

    void AIScentSmokeRoutine::Leave(GameModeContext& ctx, AIScentSmokeData& data, GameModeExitReason)
    {
        if (data.FogDensity > 0.0f)
            ctx.EngineRef.GetRenderWorld().SetVolumetricFogParameters(data.PreviousFog);
        if (data.TrailId != AI::kInvalidScentTrailId)
            if (auto* ai = AI::FindAIModule(Module::GetModuleRegistry()))
                ai->GetScentTrails().RemoveTrail(data.TrailId);
        data = {};
    }
}

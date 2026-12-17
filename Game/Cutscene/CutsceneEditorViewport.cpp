// 自由なカメラのショットを切り替え、カメラとアクターの現在の値をキーに取り込む。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorViewport.h"

#include "Cinematic/CameraBlend.h"
#include "Cinematic/ICinematicModule.h"
#include "Core/Public/Component/CameraComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/GameModeContext.h"
#include "Core/Public/Input/InputRouter.h"
#include "Core/Public/Math/QuaternionUtils.h"
#include "Core/Public/Object/Entity.h"
#include "Core/Public/Object/World.h"
#include "Cutscene/CutsceneEditorState.h"
#include "Cutscene/GameCutsceneBridge.h"
#include "imgui.h"
#include <cmath>
#include <cstdio>
#include <numbers>

namespace Game::Cutscene
{
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::GameMode::GameModeContext;
    using NorvesLib::Core::Rendering::CameraProxy;
    using namespace NorvesLib::Modules::Cinematic;
    namespace Math = NorvesLib::Math;

    namespace
    {
        constexpr float DegreesPerRadian = 180.0f / std::numbers::pi_v<float>;

        CameraDirector* FindDirector()
        {
            auto* module = FindCinematicModule(NorvesLib::Core::Module::GetModuleRegistry());
            return module ? &module->GetCameraDirector() : nullptr;
        }

        bool IsReady(const CutsceneEditorState& state)
        {
            return state.bDocumentLoaded && state.PlayerStatus == CutsceneEditorPlayerStatus::Ready;
        }

        float PositiveOr(float value, float fallback)
        {
            return std::isfinite(value) && value > 0.0f ? value : fallback;
        }

        void DragLens(const char* label, float& value, float speed)
        {
            const float previous = value;
            if (ImGui::DragFloat(label, &value, speed))
                value = std::isfinite(value) ? PositiveOr(value, 0.001f) : previous;
        }

        void CopyPose(const CameraProxy& pose, CameraProxy& camera)
        {
            camera.PositionX = pose.PositionX;
            camera.PositionY = pose.PositionY;
            camera.PositionZ = pose.PositionZ;
            camera.ForwardX = pose.ForwardX;
            camera.ForwardY = pose.ForwardY;
            camera.ForwardZ = pose.ForwardZ;
            camera.UpX = pose.UpX;
            camera.UpY = pose.UpY;
            camera.UpZ = pose.UpZ;
            camera.RightX = pose.RightX;
            camera.RightY = pose.RightY;
            camera.RightZ = pose.RightZ;
        }

        void ReportKey(CutsceneEditorState& state, const char* subject, TimelineTick tick, bool written, bool released = false)
        {
            char message[128];
            const auto frame = tick / state.Model.GetTicksPerFrame();
            if (written && released)
                std::snprintf(message, sizeof(message), "%sのキーを書き、追跡を外しました(フレーム %lld)", subject, static_cast<long long>(frame));
            else if (written)
                std::snprintf(message, sizeof(message), "%sのキーを書きました(フレーム %lld)", subject, static_cast<long long>(frame));
            else
                std::snprintf(message, sizeof(message), "%sのキーを書けませんでした", subject);
            state.StatusMessage = message;
        }

        int32_t FindShot(const TimelineCameraTrack& camera, TimelineTick tick)
        {
            int32_t best = -1;
            for (size_t i = 0; i < camera.Shots.size(); ++i)
            {
                const auto& shot = camera.Shots[i];
                // 開始時刻が同じなら、後から見つかったショットを優先する。
                if (shot.Start <= tick && tick <= shot.End && (best < 0 || shot.Start >= camera.Shots[best].Start))
                    best = static_cast<int32_t>(i);
            }
            return best;
        }

        bool IsTrackLocked(const CutsceneEditorState& state, size_t index)
        {
            return index < state.TrackFlags.size() && state.TrackFlags[index].bLocked;
        }

        bool TracksFocus(const TimelineCameraShot& shot)
        {
            return shot.Focus.Mode == TimelineFocusMode::Actor || shot.Focus.Mode == TimelineFocusMode::Point;
        }

        void WriteActorKey(CutsceneEditorState& state, const String& name, const Math::Transform& world)
        {
            const TimelineTick tick = state.Model.SnapTick(state.Playhead);
            const auto& tracks = state.Model.GetTimeline().Tracks;
            size_t index = 0;
            for (; index < tracks.size(); ++index)
            {
                const auto& track = tracks[index];
                if (track.Kind != TimelineTrackKind::Transform || track.Transform.Actor != name)
                    continue;
                if (IsTrackLocked(state, index))
                {
                    state.StatusMessage = "ロック中のトラックには書けません";
                    return;
                }
                if (track.Transform.Space == TimelineSpace::Parent)
                {
                    state.StatusMessage = "親の空間のトラックには書けません";
                    return;
                }
                break;
            }
            if (index == tracks.size() && !state.Model.AddTrack(TimelineTrackKind::Transform, name, name))
            {
                ReportKey(state, "アクター", tick, false);
                return;
            }

            const auto track = static_cast<int32_t>(index);
            const bool written = state.Model.AddKeys(tick, {
                {{track, -1, TimelineChannelId::TransformPosition}, TimelineKeyValue::FromVector3(world.position)},
                {{track, -1, TimelineChannelId::TransformRotation}, TimelineKeyValue::FromQuaternion(world.rotation)}
            });
            ReportKey(state, "アクター", tick, written);
        }
    } // namespace

    CutsceneEditorViewport::CameraKeyTarget CutsceneEditorViewport::FindCameraKeyTarget(const CutsceneEditorState& state)
    {
        const TimelineTick previewTick = state.Playhead;
        const TimelineTick keyTick = state.Model.SnapTick(previewTick);
        const auto& tracks = state.Model.GetTimeline().Tracks;
        const auto revision = state.Model.GetRevision();
        const auto selected = state.SelectedTrack;
        if (selected >= 0 && static_cast<size_t>(selected) < tracks.size() && tracks[selected].Kind == TimelineTrackKind::Camera)
            return {selected, FindShot(tracks[selected].Camera, keyTick), revision};

        // プレビューと同じ再生位置でトラックを決め、その中でスナップ後の時刻を含むショットを探す。
        for (size_t i = 0; i < tracks.size(); ++i)
        {
            const auto& track = tracks[i];
            if (track.Kind != TimelineTrackKind::Camera || !IsCutsceneEditorTrackPreviewed(state, i))
                continue;
            if (FindShot(track.Camera, previewTick) >= 0)
                return {static_cast<int32_t>(i), FindShot(track.Camera, keyTick), revision};
        }
        return {-1, -1, revision};
    }

    void CutsceneEditorViewport::WriteCameraKey(CutsceneEditorState& state)
    {
        const TimelineTick tick = state.Model.SnapTick(state.Playhead);
        const auto target = FindCameraKeyTarget(state);
        const auto track = target.Track;
        const auto shot = target.Shot;
        // スナップ後の位置にショットがなければ、ロックを解除しても書き込めない。
        if (shot < 0)
        {
            state.StatusMessage = "再生ヘッドの位置にショットがありません";
            return;
        }
        if (track >= 0 && IsTrackLocked(state, track))
        {
            state.StatusMessage = "ロック中のトラックには書けません";
            return;
        }
        // 依頼後に再生が進んだり文書が変わったりしても、別のショットに確認結果を適用しない。
        if (target != m_CameraKeyTarget)
        {
            state.StatusMessage = "書き込み先が変わりました。もう一度キーを取り込んでください";
            return;
        }

        const auto& camera = m_Camera;
        const Math::Vector3 position{camera.PositionX, camera.PositionY, camera.PositionZ};
        const Math::Vector3 forward{camera.ForwardX, camera.ForwardY, camera.ForwardZ};
        const Math::Vector3 up{camera.UpX, camera.UpY, camera.UpZ};
        const auto rotation = Math::QuaternionUtils::LookRotation(forward, up);
        using enum TimelineChannelId;
        const NorvesLib::Core::Container::VariableArray<TimelineKeyEdit> keys{
            {{track, shot, CameraPosition}, TimelineKeyValue::FromVector3(position)},
            {{track, shot, CameraRotation}, TimelineKeyValue::FromQuaternion(rotation)},
            {{track, shot, CameraFocalLengthMm}, TimelineKeyValue::FromFloat(camera.Cinematic.Lens.FocalLengthMm)},
            {{track, shot, CameraAperture}, TimelineKeyValue::FromFloat(camera.Aperture)},
            {{track, shot, CameraFocusDistance}, TimelineKeyValue::FromFloat(camera.FocusDistance)},
            {{track, shot, CameraExposureEV100}, TimelineKeyValue::FromFloat(camera.EV100)}
        };
        const bool written = m_bReleaseTracking
            ? state.Model.AddShotKeysReleasingTracking(track, shot, tick, keys)
            : state.Model.AddKeys(tick, keys);
        ReportKey(state, "カメラ", tick, written, m_bReleaseTracking);
    }

    void CutsceneEditorViewport::Enter(GameModeContext& ctx, GameCutsceneBridge& bridge)
    {
        if (m_bRegistered)
            return;

        m_Bridge = &bridge;
        bridge.CollectActorNames(m_ActorNames);
        m_SelectedActor = 0;
        ctx.EngineRef.GetInputRouter().RegisterController(&m_Collector, NorvesLib::Core::Input::InputRouter::PriorityGame);
        m_bRegistered = true;
    }

    void CutsceneEditorViewport::InitializeCamera(const CameraDirector& director)
    {
        m_Camera = director.HasOutput() ? director.GetLastOutput() : CameraProxy{};
        const Math::Vector3 position{m_Camera.PositionX, m_Camera.PositionY, m_Camera.PositionZ};
        const float yaw = std::atan2(-m_Camera.ForwardX, m_Camera.ForwardZ);
        const float pitch = std::atan2(m_Camera.ForwardY, std::hypot(m_Camera.ForwardX, m_Camera.ForwardZ));
        m_Controller.Initialize(position, yaw * DegreesPerRadian, pitch * DegreesPerRadian);

        m_Camera.Cinematic.Lens.FocalLengthMm = PositiveOr(ResolveEffectiveFocalLengthMm(m_Camera), 35.0f);
        m_Camera.Aperture = PositiveOr(m_Camera.Aperture, CameraProxy{}.Aperture);
        m_Camera.FocusDistance = PositiveOr(m_Camera.FocusDistance, 1.0f);
        if (!std::isfinite(m_Camera.EV100))
            m_Camera.EV100 = CameraProxy{}.EV100;
    }

    void CutsceneEditorViewport::ReleaseCamera()
    {
        if (!m_Shot.IsValid())
            return;
        if (auto* director = FindDirector())
            director->ReleaseShot(m_Shot, BlendSpec{});
        m_Shot = {};
    }

    void CutsceneEditorViewport::TickCamera(CutsceneEditorState& state, bool bSeekedThisFrame, float deltaTime)
    {
        const bool captured = state.bImGuiWantsMouse || state.bImGuiWantsKeyboard;
        if (captured)
            m_Collector.ResetAll();

        if (state.bLookThroughCamera)
        {
            ReleaseCamera();
            m_Collector.ResetFrame();
            return;
        }

        auto* director = FindDirector();
        if (!director)
        {
            m_Collector.ResetAll();
            m_Shot = {};
            if (m_bRequestCameraKey)
                ReportKey(state, "カメラ", state.Model.SnapTick(state.Playhead), false);
            return;
        }

        if (!m_Shot.IsValid())
            InitializeCamera(*director);
        if (!captured)
        {
            m_Controller.Update(m_Collector.BuildFrameInputState(), deltaTime);
            m_Collector.ResetFrame();
        }

        CameraProxy pose;
        m_Controller.ApplyTo(pose);
        CopyPose(pose, m_Camera);

        // 露出の再計算による丸めを編集欄やキーへ持ち込まない。
        CameraShotState shot;
        auto& camera = shot.Camera;
        camera = m_Camera;
        const auto& lens = camera.Cinematic.Lens;
        camera.FieldOfView = static_cast<float>(std::atan(lens.SensorHeightMm / (2.0 * lens.FocalLengthMm)) * 360.0 / std::numbers::pi);
        const float shutter = static_cast<float>(double(camera.Aperture) * camera.Aperture * 100.0 /
                                                 (camera.ISO * std::exp2(double(camera.EV100))));
        if (!NorvesLib::Core::Component::CameraComponent::TryBuildExposureSnapshot(
                camera.Aperture, shutter, camera.ISO, camera.ExposureCompensation, camera))
            camera.EV100 = m_Camera.EV100;

        // プレイヤーが新しいショットを積んでも、自由なカメラの姿勢を保ったまま最上段に戻す。
        if (bSeekedThisFrame)
            ReleaseCamera();
        if (!m_Shot.IsValid() || !director->UpdateShot(m_Shot, shot))
            m_Shot = director->PushShot(shot, BlendSpec{});

        if (m_bRequestCameraKey && IsReady(state))
            WriteCameraKey(state);
    }

    void CutsceneEditorViewport::TickActor(GameModeContext& ctx, CutsceneEditorState& state, bool bSeekedThisFrame)
    {
        if (!IsReady(state) || m_SelectedActor >= m_ActorNames.size())
        {
            m_DisplayedActorId = 0;
            return;
        }

        const auto& name = m_ActorNames[m_SelectedActor];
        const auto& timeline = state.Model.GetTimeline();
        const auto actorIndex = timeline.FindActorIndex(name);
        if (actorIndex < 0)
        {
            m_DisplayedActorId = 0;
            if (m_bRequestActorKey)
                state.StatusMessage = "このアクターはカットシーンに登録されていません";
            return;
        }
        if (timeline.Actors[actorIndex].Source == TimelineActorSource::Spawn)
        {
            m_DisplayedActorId = 0;
            if (m_bRequestActorKey || m_bSetPosition || m_bSetRotation)
                state.StatusMessage = "カットシーンが生成するアクターはここでは編集できません";
            return;
        }

        uint64_t id = 0;
        auto* entity = m_Bridge->TryFindActor(name, id) ? ctx.WorldRef.FindEntityByObjectId(id) : nullptr;
        if (!entity || entity->IsPendingDestroy())
        {
            m_DisplayedActorId = 0;
            if (m_bRequestActorKey || m_bSetPosition || m_bSetRotation)
                state.StatusMessage = "アクターが見つかりません";
            return;
        }

        // 選択や登録が変わったときに、前のアクターの値を適用しない。
        const bool hasParent = entity->GetParentEntity() != nullptr;
        const bool changed = id != m_DisplayedActorId || hasParent != m_bActorHasParent;
        m_bActorHasParent = hasParent;
        if (!changed && !hasParent)
        {
            if (m_bSetPosition)
                entity->SetPosition(m_Position[0], m_Position[1], m_Position[2]);
            if (m_bSetRotation)
            {
                const Math::Vector3 angles{m_RotationDegrees[0], m_RotationDegrees[1], m_RotationDegrees[2]};
                entity->SetRotation(Math::QuaternionUtils::FromEulerAngles(angles * (1.0f / DegreesPerRadian)));
            }
        }

        if (!changed && !bSeekedThisFrame && !m_bRequestActorKey)
            return;

        // 親子の変換を同じフレームで動かした直後は、子のキャッシュがまだ古いことがある。
        const bool moved = bSeekedThisFrame || m_bSetPosition || m_bSetRotation;
        const auto world = moved && hasParent ? entity->EvaluateWorldTransform() : entity->GetWorldTransform();
        if (changed || bSeekedThisFrame)
        {
            m_DisplayedActorId = id;
            m_Position[0] = world.position.x;
            m_Position[1] = world.position.y;
            m_Position[2] = world.position.z;
            const auto degrees = Math::QuaternionUtils::ToEulerAngles(world.rotation) * DegreesPerRadian;
            m_RotationDegrees[0] = degrees.x;
            m_RotationDegrees[1] = degrees.y;
            m_RotationDegrees[2] = degrees.z;
        }
        if (m_bRequestActorKey)
            WriteActorKey(state, name, world);
    }

    void CutsceneEditorViewport::Tick(GameModeContext& ctx, CutsceneEditorState& state, bool bSeekedThisFrame, float deltaTime)
    {
        if (!m_bRegistered)
            return;
        TickCamera(state, bSeekedThisFrame, deltaTime);
        TickActor(ctx, state, bSeekedThisFrame);
        m_bRequestCameraKey = m_bRequestActorKey = false;
        m_bReleaseTracking = false;
        m_bSetPosition = m_bSetRotation = false;
    }

    void CutsceneEditorViewport::Leave(GameModeContext& ctx)
    {
        if (!m_bRegistered)
            return;
        ReleaseCamera();
        ctx.EngineRef.GetInputRouter().UnregisterController(&m_Collector);
        m_bRegistered = false;
        m_Collector.ResetAll();
        m_Bridge = nullptr;
        m_ActorNames.clear();
        m_DisplayedActorId = 0;
        m_bRequestCameraKey = m_bRequestActorKey = false;
        m_bReleaseTracking = false;
        m_bSetPosition = m_bSetRotation = false;
    }

    void CutsceneEditorViewport::DrawCameraKeyButton(const CutsceneEditorState& state)
    {
        constexpr const char* popup = "カメラの追跡###cameraTracking";
        const bool enabled = IsReady(state) && !state.bLookThroughCamera && m_Shot.IsValid();
        ImGui::BeginDisabled(!enabled);
        const bool pressed = ImGui::Button("キー: 現在のカメラ##keyCamera");
        ImGui::EndDisabled();
        if (!pressed && !ImGui::IsPopupOpen(popup))
            return;

        const auto target = FindCameraKeyTarget(state);
        const auto* shot = target.Shot < 0 ? nullptr : &state.Model.GetTimeline().Tracks[target.Track].Camera.Shots[target.Shot];
        if (pressed)
        {
            m_CameraKeyTarget = target;
            if (!shot || IsTrackLocked(state, target.Track) || (!shot->LookAt.bEnabled && !TracksFocus(*shot)))
            {
                m_bRequestCameraKey = true;
                return;
            }
            ImGui::OpenPopup(popup);
        }
        if (!ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
            return;

        if (!enabled || !shot || target != m_CameraKeyTarget)
        {
            ImGui::TextUnformatted("書き込み先が変わりました。もう一度キーを取り込んでください");
        }
        else
        {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
            if (shot->LookAt.bEnabled)
            {
                ImGui::Text("このショットは注視先(%s)を追いかけています。", shot->LookAt.Actor.c_str());
                ImGui::TextUnformatted("追跡を残すと、取り込んだ向きは再生で使われません。");
            }
            if (TracksFocus(*shot))
                ImGui::TextUnformatted("ピントの追跡を残すと、取り込んだピントの距離は再生で使われません。");
            ImGui::PopTextWrapPos();
            if (ImGui::Button("追跡を外して書く"))
            {
                m_bReleaseTracking = true;
                m_bRequestCameraKey = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("追跡を残して書く"))
                m_bRequestCameraKey = true;
            ImGui::SameLine();
        }
        if (ImGui::Button("やめる") || m_bRequestCameraKey)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void CutsceneEditorViewport::DrawImGui(CutsceneEditorState& state)
    {
        ImGui::TextUnformatted("カメラとアクター");
        ImGui::TextUnformatted(state.bLookThroughCamera ? "演出のカメラで見ています" : "自由なカメラで見ています");
        ImGui::TextWrapped("右ボタン + マウスで向きを変えます\n"
                           "WASD で前後左右  E/Q で上下に移動\n"
                           "Shift で速く  ホイールで速さを調整");

        const bool ready = IsReady(state);
        ImGui::BeginDisabled(state.bLookThroughCamera || !m_Shot.IsValid());
        if (!state.bLookThroughCamera)
        {
            DragLens("焦点距離(mm)##focalLength", m_Camera.Cinematic.Lens.FocalLengthMm, 0.1f);
            DragLens("絞り(F)##aperture", m_Camera.Aperture, 0.01f);
            DragLens("ピント(m)##focus", m_Camera.FocusDistance, 0.01f);
            const float previousEV100 = m_Camera.EV100;
            if (ImGui::DragFloat("EV100##exposure", &m_Camera.EV100, 0.05f) && !std::isfinite(m_Camera.EV100))
                m_Camera.EV100 = previousEV100;
        }
        ImGui::EndDisabled();
        DrawCameraKeyButton(state);
        if (state.bLookThroughCamera)
            ImGui::TextDisabled("カメラ越しに見るを外すと使えます");

        ImGui::Separator();
        const auto& timeline = state.Model.GetTimeline();
        const bool hasActor = m_SelectedActor < m_ActorNames.size();
        const char* preview = hasActor ? m_ActorNames[m_SelectedActor].c_str() : "なし";
        ImGui::BeginDisabled(!ready || !hasActor);
        if (ImGui::BeginCombo("アクター##actor", preview))
        {
            for (size_t i = 0; i < m_ActorNames.size(); ++i)
            {
                const auto& name = m_ActorNames[i];
                ImGui::PushID(static_cast<int>(i));
                const bool selected = i == m_SelectedActor;
                String label = name;
                const auto actorIndex = timeline.FindActorIndex(name);
                if (actorIndex < 0)
                    label += " (未登録)";
                else if (timeline.Actors[actorIndex].Source == TimelineActorSource::Spawn)
                    label += " (生成)";
                label += "###actorName";
                if (ImGui::Selectable(label.c_str(), selected) && !selected)
                {
                    m_SelectedActor = i;
                    m_DisplayedActorId = 0;
                    m_bSetPosition = m_bSetRotation = m_bRequestActorKey = false;
                }
                if (selected)
                    ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }

        const bool hasParent = m_DisplayedActorId != 0 && m_bActorHasParent;
        ImGui::BeginDisabled(m_DisplayedActorId == 0 || hasParent);
        if (ImGui::DragFloat3("位置##actorPosition", m_Position, 0.01f))
            m_bSetPosition = true;
        if (ImGui::DragFloat3("回転(度)##actorRotation", m_RotationDegrees, 0.5f))
            m_bSetRotation = true;
        ImGui::EndDisabled();
        ImGui::PushTextWrapPos(0.0f);
        if (hasParent)
            ImGui::TextDisabled("親を持つアクターはここでは置き直せません");
        else
            ImGui::TextDisabled("キーを書かずに再生ヘッドを動かすと演出の値に戻ります");
        ImGui::PopTextWrapPos();
        if (ImGui::Button("キー: アクター##keyActor"))
            m_bRequestActorKey = true;
        ImGui::EndDisabled();
    }
} // namespace Game::Cutscene

#endif

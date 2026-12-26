// ファストトラベル中のワールド操作と、移動後のカメラとセンサーの更新を引き受ける。
#pragma once

#include "IFastTravelHost.h"

namespace NorvesLib::Core
{
    class Entity;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Modules::Physics
{
    class CharacterBodyComponent;
} // namespace NorvesLib::Modules::Physics

namespace Game::FastTravel
{
    // GameThread 専用。借りたエンジンを破棄する前に Detach する。
    class FastTravelHost final : public IFastTravelHost
    {
    public:
        FastTravelHost() = default;
        ~FastTravelHost() override;
        FastTravelHost(const FastTravelHost&) = delete;
        FastTravelHost& operator=(const FastTravelHost&) = delete;
        FastTravelHost(FastTravelHost&&) = delete;
        FastTravelHost& operator=(FastTravelHost&&) = delete;

        void Attach(NorvesLib::Core::Engine::Engine& engine);
        void Detach();
        bool IsAttached() const { return m_Engine != nullptr; }

        void SetFadeAlpha(float alpha) override;
        void PushPause(NorvesLib::Core::Engine::EPauseReason reason) override;
        void PopPause(NorvesLib::Core::Engine::EPauseReason reason) override;
        bool RequestSnapLoad(const NorvesLib::Math::Vector3& position) override;
        EFastTravelSnapStatus GetSnapLoadStatus() const override { return m_Snap.Status; }
        void CancelSnapLoad() override;
        bool RequestTeleport(const NorvesLib::Math::Vector3& position, float yawDegrees) override;
        bool IsTeleportApplied() const override { return m_Teleport.bFinished; }
        bool ResolveTeleport() override;
        uint64_t GetRenderedFrameCount() const override;
        bool HasPendingAsyncAssets() const override;
        void AdvanceTime(double minutes) override;
        void RequestAutosave(const Container::String& reason) override;

        void Prefetch(const NorvesLib::Math::Vector3& position);
        void ClearPrefetch();
        // 物理と追従カメラの更新が済んだ OnLateUpdate の先頭で呼ぶ。
        void LateUpdate(float dt);

    private:
        struct SnapRequest
        {
            uint64_t Serial = 0;
            EFastTravelSnapStatus Status = EFastTravelSnapStatus::Pending;
            bool bOwnsLoad = false; // 読み込み中、または Ready の後で到着を待っている。
        };

        struct TeleportRequest
        {
            uint64_t RootId = 0;
            uint64_t CameraOwnerId = 0;
            uint64_t SpringArmId = 0;
            uint64_t CameraId = 0;
            uint64_t BodyId = 0; // 0 なら世界変換を直接書き換えた。
            uint64_t MotionGeneration = 0;
            uint64_t StepSerial = 0;
            NorvesLib::Math::Vector3 StartPosition; // 再要求しても最初の位置を保つ。
            NorvesLib::Math::Vector3 Position;
            float YawDegrees = 0.0f;
            bool bPositionApplied = false; // 向きを再要求しても、一度反映されたことを残す。
            bool bFinished = false;

            bool QueueMotion(NorvesLib::Modules::Physics::CharacterBodyComponent& body);
        };

        bool TryFinishTeleport(float dt, bool bRetry);
        void CancelPendingMotion(NorvesLib::Core::Entity& root);

        NorvesLib::Core::Engine::Engine* m_Engine = nullptr;
        uint32_t m_PauseCounts[static_cast<size_t>(NorvesLib::Core::Engine::EPauseReason::Count)]{};
        float m_FadeAlpha = 0.0f;
        bool m_bHasPrefetch = false;
        SnapRequest m_Snap;
        TeleportRequest m_Teleport;
    };
} // namespace Game::FastTravel

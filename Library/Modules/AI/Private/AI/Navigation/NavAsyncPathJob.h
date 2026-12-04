// 不変の格子で経路を探し、完了した結果を GameThread に渡す。
#pragma once

#include "AI/Navigation/NavigationService.h"

namespace NorvesLib::Modules::AI
{
    struct NavAsyncSnapshot
    {
        NavGrid Grid;
        NavDynamicOverlay Overlay;
        uint64_t GridVersion;
        uint32_t OverlaySerial;
    };

    /// GameThread だけが参照・更新する。古い仕事はサービスの終了後もこの受け口を保持できる。
    struct NavAsyncSink
    {
        NavigationService* Service;
    };

    class NavAsyncPathJob final : public Thread::IFrameAsyncJob
    {
    public:
        NavAsyncPathJob(Core::Container::TSharedPtr<const NavAsyncSnapshot> snapshot,
                        Core::Container::TSharedPtr<NavAsyncSink> sink, PathHandle handle, uint32_t serial,
                        const Math::Vector3& start, const Math::Vector3& goal, const NavPathQuery& query);
        void Execute(const Thread::FrameAsyncExecuteContext& context) override;
        void Deliver() override;
        void Discard(Thread::FrameAsyncOutcome outcome) override;

    private:
        friend class NavigationService;

        Core::Container::TSharedPtr<const NavAsyncSnapshot> m_Snapshot;
        Core::Container::TSharedPtr<NavAsyncSink> m_Sink;
        PathHandle m_Handle;
        uint32_t m_Serial;
        Math::Vector3 m_Start;
        Math::Vector3 m_Goal;
        NavPathQuery m_Query;
        NavPathFinish m_Result;
        bool m_bFinished = false;
    };
}

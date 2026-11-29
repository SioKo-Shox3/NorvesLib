#include "AI/Navigation/NavAsyncPathJob.h"

#include <utility>

namespace NorvesLib::Modules::AI
{
    NavAsyncPathJob::NavAsyncPathJob(Core::Container::TSharedPtr<const NavAsyncSnapshot> snapshot,
                                     Core::Container::TSharedPtr<NavAsyncSink> sink, PathHandle handle, uint32_t serial,
                                     const Math::Vector3& start, const Math::Vector3& goal, const NavPathQuery& query)
        : m_Snapshot(std::move(snapshot)), m_Sink(std::move(sink)), m_Handle(handle), m_Serial(serial),
          m_Start(start), m_Goal(goal), m_Query(query)
    {
    }

    void NavAsyncPathJob::Execute(const Thread::FrameAsyncExecuteContext& context)
    {
        if (context.IsCancelRequested())
        {
            return;
        }
        NavPathfinder pathfinder;
        pathfinder.Begin(m_Snapshot->Grid, m_Query, &m_Snapshot->Overlay);
        ENavSearchState state = pathfinder.GetState();
        while (state == ENavSearchState::InProgress && !context.IsCancelRequested())
        {
            state = pathfinder.Step(4096);
        }
        if (!context.IsCancelRequested())
        {
            m_bFinished = FinishNavPath(m_Snapshot->Grid, m_Snapshot->Overlay, pathfinder, state,
                                        m_Start, m_Goal, m_Query, m_Result);
        }
    }

    void NavAsyncPathJob::Deliver()
    {
        if (m_Sink->Service)
        {
            m_Sink->Service->DeliverAsyncPath(*this);
        }
    }

    void NavAsyncPathJob::Discard(Thread::FrameAsyncOutcome outcome)
    {
        if (m_Sink->Service)
        {
            m_Sink->Service->DiscardAsyncPath(*this, outcome);
        }
    }
}

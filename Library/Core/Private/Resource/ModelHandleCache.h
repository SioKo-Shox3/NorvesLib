#pragma once

#include "Container/Containers.h"
#include "Delegate/Delegate.h"
#include "Rendering/RenderTypes.h"
#include "Text/IdentityPool.h"
#include "Thread/Mutex.h"

namespace NorvesLib::Core::ResourceIO
{
    struct ModelCacheAcquireResult
    {
        bool bFound = false;
        Rendering::ModelHandle Handle = Rendering::ModelHandle::Invalid();
    };

    struct ModelCachePublishResult
    {
        Rendering::ModelHandle ResolvedHandle = Rendering::ModelHandle::Invalid();
        bool bPublished = false;
        Container::VariableArray<Rendering::ModelHandle> HandlesToRelease;
    };

    struct ModelCacheReleaseResult
    {
        bool bManaged = false;
        Rendering::ModelHandle HandleToRelease = Rendering::ModelHandle::Invalid();
        bool bLastCurrentLeaseReleased = false;
    };

    struct ModelCacheHandleBatch
    {
        Container::VariableArray<Rendering::ModelHandle> HandlesToRelease;
    };

    class ModelHandleCache final
    {
    public:
        ModelCacheAcquireResult Acquire(const Container::String& key, bool bAddExternalLease);
        ModelCachePublishResult PublishOrAcquire(const Container::String& key,
                                                 Rendering::ModelHandle candidate,
                                                 uint32_t externalLeaseCount);
        ModelCacheHandleBatch RetireCurrent();
        ModelCacheReleaseResult ReleaseLease(Rendering::ModelHandle handle);
        // 現行世代で参照がない間だけ、ロック内で解放待ちへの登録を試みる。登録先からキャッシュを呼び戻さないこと。
        void DetachUnusedCurrentIf(Rendering::ModelHandle handle, const Delegate<bool>& tryQueueRelease);
        ModelCacheHandleBatch DrainAll();

    private:
        struct Entry
        {
            Rendering::ModelHandle Handle = Rendering::ModelHandle::Invalid();
            uint32_t ExternalLeaseCount = 0;
        };

        mutable Thread::Mutex m_Mutex;
        Container::UnorderedMap<Identity, Entry, Identity::Hasher> m_Current;
        Container::Map<uint64_t, Entry> m_Retired;
        Container::Set<uint64_t> m_ManagedIds;
    };
} // namespace NorvesLib::Core::ResourceIO

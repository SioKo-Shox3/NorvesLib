#include "VulkanDevice.h"
#include "VulkanFormatTable.h"
#include "VulkanBuffer.h"
#include "VulkanAccelerationStructure.h"
#include "VulkanTexture.h"
#include "VulkanSparseMemoryBlock.h"
#include "VulkanSampler.h"
#include "VulkanShader.h"
#include "VulkanShaderCompiler.h"
#include "VulkanSlangCompiler.h"
#include "VulkanPipeline.h"
#include "VulkanRayTracingPipeline.h"
#include "VulkanRenderPass.h"
#include "VulkanFramebuffer.h"
#include "VulkanDescriptorSet.h"
#include "VulkanCommandList.h"
#include "VulkanSwapChain.h"
#include "VulkanGPUResourceAllocator.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include <iostream>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <limits>
#include <cstring>
#include <cstdlib>
#include "Container/Containers.h"
#include "Thread/Mutex.h"
#include "Debug/Stats.h"
#include "Diagnostics/CrashReporter.h"
#include "Platform/PlatformCrash.h"
#include "Platform/PlatformFile.h"
#include "Platform/RuntimePaths.h"
#include <exception>
#include <chrono>
#include <cstdio>
#if NORVES_ENABLE_STATS
#include <Windows.h>
#include <DbgHelp.h>
#pragma comment(lib, "dbghelp.lib")
#endif

// Dynamic dispatcherの定義
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace NorvesLib::RHI::Vulkan
{
    namespace
    {
        constexpr uint32_t PipelineCacheMagic = 0x4350564e; // ファイル先頭の NVPC
        constexpr uint32_t PipelineCacheVersion = 1;
        constexpr size_t PipelineCacheHeaderSize = 56;
        constexpr size_t MaxPipelineCacheFileSize = 512 * 1024 * 1024;
        constexpr size_t VulkanPipelineCacheHeaderSize = 32;

        template <typename T>
        T ReadLittleEndian(const uint8_t *bytes)
        {
            T value = 0;
            for (size_t index = 0; index < sizeof(T); ++index)
            {
                value |= static_cast<T>(bytes[index]) << (8 * index);
            }
            return value;
        }

        template <typename T>
        void WriteLittleEndian(uint8_t *bytes, T value)
        {
            for (size_t index = 0; index < sizeof(T); ++index)
            {
                bytes[index] = static_cast<uint8_t>(value >> (8 * index));
            }
        }

        uint64_t HashPipelineCacheData(const uint8_t *data, size_t size)
        {
            uint64_t hash = 14695981039346656037ull;
            for (size_t index = 0; index < size; ++index)
            {
                hash ^= data[index];
                hash *= 1099511628211ull;
            }
            return hash;
        }

        const char *FindPipelineCacheRejectionReason(
            const VariableArray<uint8_t> &bytes, const vk::PhysicalDeviceProperties &properties)
        {
            if (bytes.size() < PipelineCacheHeaderSize || bytes.size() > MaxPipelineCacheFileSize)
            {
                return "file_size";
            }

            const uint8_t *header = bytes.data();
            if (ReadLittleEndian<uint32_t>(header) != PipelineCacheMagic)
            {
                return "magic_mismatch";
            }
            if (ReadLittleEndian<uint32_t>(header + 4) != PipelineCacheVersion)
            {
                return "version_mismatch";
            }
            if (ReadLittleEndian<uint32_t>(header + 8) != properties.vendorID ||
                ReadLittleEndian<uint32_t>(header + 12) != properties.deviceID)
            {
                return "device_mismatch";
            }
            if (std::memcmp(header + 16, properties.pipelineCacheUUID.data(), VK_UUID_SIZE) != 0)
            {
                return "uuid_mismatch";
            }
            if (ReadLittleEndian<uint32_t>(header + 32) != properties.driverVersion)
            {
                return "driver_mismatch";
            }

            const uint8_t *data = header + PipelineCacheHeaderSize;
            const size_t dataSize = bytes.size() - PipelineCacheHeaderSize;
            if (ReadLittleEndian<uint64_t>(header + 40) != dataSize || dataSize < VulkanPipelineCacheHeaderSize)
            {
                return "data_size";
            }
            if (ReadLittleEndian<uint64_t>(header + 48) != HashPipelineCacheData(data, dataSize))
            {
                return "hash_mismatch";
            }

            // VkPipelineCacheHeaderVersionOne の各フィールドをバイト列から読む。
            const uint32_t headerSize = ReadLittleEndian<uint32_t>(data);
            if (headerSize < VulkanPipelineCacheHeaderSize || headerSize > dataSize)
            {
                return "vulkan_header_size";
            }
            if (ReadLittleEndian<uint32_t>(data + 4) != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
            {
                return "vulkan_header_version";
            }
            if (ReadLittleEndian<uint32_t>(data + 8) != properties.vendorID ||
                ReadLittleEndian<uint32_t>(data + 12) != properties.deviceID)
            {
                return "vulkan_device_mismatch";
            }
            if (std::memcmp(data + 16, properties.pipelineCacheUUID.data(), VK_UUID_SIZE) != 0)
            {
                return "vulkan_uuid_mismatch";
            }
            return nullptr;
        }

        enum class SingleTimeCommandFailurePointForTesting : uint32_t
        {
            None,
            End,
            Submit,
            Wait,
            WaitAndFallback
        };

        struct DeferredSingleTimeCommandBuffer
        {
            vk::Device device;
            vk::CommandPool commandPool;
            vk::CommandBuffer commandBuffer;
        };

        thread_local VulkanDevice *g_testFailureDevice = nullptr;
        thread_local SingleTimeCommandFailurePointForTesting g_testFailurePoint =
            SingleTimeCommandFailurePointForTesting::None;
        thread_local VulkanDevice *g_lastTestFailureDevice = nullptr;
        thread_local uint32_t g_testFailureHitCount = 0;
        thread_local VulkanDevice *g_waitIdleFailureDevice = nullptr;
        thread_local uint32_t g_waitIdleFailuresRemaining = 0;
        thread_local VulkanDevice *g_lastWaitIdleFailureDevice = nullptr;
        thread_local uint32_t g_waitIdleFailureHitCount = 0;
        std::atomic<bool> g_validationErrorCaptureActive{false};
        std::atomic<uint32_t> g_validationErrorCaptureHitCount{0};
        std::atomic<uint32_t> g_safeDeviceTeardownLeakCount{0};
        // vkDeviceWaitIdle を呼んだ回数（GPU を待たない経路のテスト用）
        std::atomic<uint64_t> g_waitIdleCallCount{0};
        // vkQueueWaitIdle（単発コマンドの完了待ち）を呼んだ回数。VulkanTexture::Update などの経路を検出する
        std::atomic<uint64_t> g_queueWaitIdleCallCount{0};
        thread_local vk::Device g_textureUpdateSyncScopeDevice{};
        thread_local vk::Device g_registeredTextureUpdateStagingDevice{};
        thread_local vk::Buffer g_registeredTextureUpdateStagingBuffer{};
        thread_local vk::DeviceMemory g_registeredTextureUpdateStagingMemory{};
        thread_local bool g_textureUpdateLayoutRollbackRequested = false;
        thread_local bool g_textureUpdateStagingDeferralRequested = false;

        ::NorvesLib::Thread::Mutex g_deferredCommandBufferMutex;
        ::NorvesLib::Core::Container::VariableArray<DeferredSingleTimeCommandBuffer> g_deferredCommandBuffers;
        size_t g_reservedDeferredCommandBufferSlots = 0;
        struct RegisteredVulkanDeviceOwner
        {
            VulkanDevice *device = nullptr;
            TWeakPtr<VulkanDevice> owner;
        };
        ::NorvesLib::Thread::Mutex g_vulkanDeviceOwnerMutex;
        VariableArray<RegisteredVulkanDeviceOwner> g_vulkanDeviceOwners;

        void RegisterVulkanDeviceOwner(const TSharedPtr<VulkanDevice> &owner)
        {
            if (!owner)
            {
                return;
            }

            ::NorvesLib::Thread::ScopedLock lock(g_vulkanDeviceOwnerMutex);
            for (RegisteredVulkanDeviceOwner &record : g_vulkanDeviceOwners)
            {
                if (record.device == owner.get())
                {
                    record.owner = owner;
                    return;
                }
            }
            g_vulkanDeviceOwners.push_back({owner.get(), owner});
        }

        void UnregisterVulkanDeviceOwner(VulkanDevice *device) noexcept
        {
            ::NorvesLib::Thread::ScopedLock lock(g_vulkanDeviceOwnerMutex);
            for (size_t index = 0; index < g_vulkanDeviceOwners.size();)
            {
                if (g_vulkanDeviceOwners[index].device == device)
                {
                    g_vulkanDeviceOwners.erase(g_vulkanDeviceOwners.begin() + index);
                }
                else
                {
                    ++index;
                }
            }
        }

        TSharedPtr<VulkanDevice> FindVulkanDeviceOwner(VulkanDevice *device) noexcept
        {
            ::NorvesLib::Thread::ScopedLock lock(g_vulkanDeviceOwnerMutex);
            for (const RegisteredVulkanDeviceOwner &record : g_vulkanDeviceOwners)
            {
                if (record.device == device)
                {
                    return record.owner.lock();
                }
            }
            return {};
        }

        void ArmVulkanSingleTimeCommandFailureForTesting(
            IDevice *device,
            SingleTimeCommandFailurePointForTesting failurePoint) noexcept
        {
            g_testFailureDevice = dynamic_cast<VulkanDevice *>(device);
            g_testFailurePoint = failurePoint;
        }

        void ReserveDeferredCommandBufferSlot()
        {
            ::NorvesLib::Thread::ScopedLock lock(g_deferredCommandBufferMutex);
            g_deferredCommandBuffers.reserve(
                g_deferredCommandBuffers.size() + g_reservedDeferredCommandBufferSlots + 1);
            ++g_reservedDeferredCommandBufferSlots;
        }

        void CancelDeferredCommandBufferSlot() noexcept
        {
            ::NorvesLib::Thread::ScopedLock lock(g_deferredCommandBufferMutex);
            if (g_reservedDeferredCommandBufferSlots > 0)
            {
                --g_reservedDeferredCommandBufferSlots;
            }
        }

        void DeferSingleTimeCommandBuffer(
            vk::Device device,
            vk::CommandPool commandPool,
            vk::CommandBuffer commandBuffer) noexcept
        {
            ::NorvesLib::Thread::ScopedLock lock(g_deferredCommandBufferMutex);
            if (g_reservedDeferredCommandBufferSlots > 0)
            {
                --g_reservedDeferredCommandBufferSlots;
            }
            g_deferredCommandBuffers.push_back({device, commandPool, commandBuffer});
        }

        void ReleaseDeferredSingleTimeCommandBuffers(vk::Device device) noexcept
        {
            ::NorvesLib::Thread::ScopedLock lock(g_deferredCommandBufferMutex);
            for (size_t index = 0; index < g_deferredCommandBuffers.size();)
            {
                const DeferredSingleTimeCommandBuffer &record = g_deferredCommandBuffers[index];
                if (record.device != device)
                {
                    ++index;
                    continue;
                }

                device.freeCommandBuffers(record.commandPool, 1, &record.commandBuffer);
                g_deferredCommandBuffers.erase(g_deferredCommandBuffers.begin() + index);
            }
        }

#if NORVES_ENABLE_STATS
        // 単発の提出（EndSingleTimeCommands。提出の後にキュー全体を待つ）の集計。開発ビルドだけ数える。
        // 呼び出し元（RHI の外で最初に現れる関数）・経由した RHI の関数・スレッドごとに、回数と
        // 描画フレーム（AdvanceObjectCacheFrame が進める番号。最初のフレームの前は 0）あたりの最大の回数、
        // 提出・待機のロックの待ちと GPU の完了の待ちの時間を持つ。
        constexpr uint32_t kImmediateSubmitStackFrames = 16;
        constexpr size_t kImmediateSubmitNameMaxLength = 160;

        struct ImmediateSubmitSymbol
        {
            String Name;
            // RHI の中（NorvesLib::RHI::）か標準ライブラリの関数。呼び出し元を探すときに飛ばす
            bool bInternal = false;
        };

        struct ImmediateSubmitCallerStats
        {
            String Via;
            String Caller;
            Thread::Thread::ThreadId ThreadId{};
            uint64_t Count = 0;
            uint64_t Frames = 0;
            uint64_t FirstFrame = 0;
            uint64_t LastFrame = 0;
            uint64_t CountInLastFrame = 0;
            uint64_t MaxPerFrame = 0;
            double LockWaitMs = 0.0;
            double GpuWaitMs = 0.0;
            double MaxGpuWaitMs = 0.0;
        };

        ::NorvesLib::Thread::Mutex g_immediateSubmitMutex;
        VariableArray<ImmediateSubmitCallerStats> g_immediateSubmitStats;
        UnorderedMap<uint64_t, ImmediateSubmitSymbol> g_immediateSubmitSymbols;
        bool g_bImmediateSubmitSymbolsInitialized = false;
        bool g_bImmediateSubmitSymbolsAvailable = false;
        bool g_bImmediateSubmitMainThreadKnown = false;
        Thread::Thread::ThreadId g_immediateSubmitMainThread{};
        bool g_bImmediateSubmitRenderThreadKnown = false;
        Thread::Thread::ThreadId g_immediateSubmitRenderThread{};
        std::atomic<uint64_t> g_immediateSubmitFrame{0};

        double ElapsedImmediateSubmitMs(std::chrono::steady_clock::time_point start)
        {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        }

        // 関数の名前をログの値に合う形にする（名前空間の前置きを落とし、空白・引用符を _ にする）
        String ShortenImmediateSubmitSymbol(const char *pName)
        {
            static constexpr const char *kPrefixes[] = {
                "NorvesLib::Core::Rendering::",
                "NorvesLib::Core::",
                "NorvesLib::RHI::Vulkan::",
                "NorvesLib::RHI::",
                "NorvesLib::",
            };
            String result;
            const char *pCursor = pName;
            while (*pCursor != '\0' && result.size() < kImmediateSubmitNameMaxLength)
            {
                bool bSkipped = false;
                for (const char *pPrefix : kPrefixes)
                {
                    const size_t prefixLength = std::strlen(pPrefix);
                    if (std::strncmp(pCursor, pPrefix, prefixLength) == 0)
                    {
                        pCursor += prefixLength;
                        bSkipped = true;
                        break;
                    }
                }
                if (bSkipped)
                {
                    continue;
                }
                const char ch = *pCursor++;
                const bool bSeparator = ch == ' ' || ch == '\t' || ch == '`' || ch == '\'' || ch == '"' || ch == '=';
                result.append(1, bSeparator ? '_' : ch);
            }
            return result;
        }

        // 戻り先のアドレスを関数の名前にする（DbgHelp。引けなければモジュールの中の位置）。
        // g_immediateSubmitMutex の下で呼ぶ（DbgHelp はスレッドをまたいで同時に呼べない）。
        const ImmediateSubmitSymbol &ResolveImmediateSubmitSymbol(void *pAddress)
        {
            const uint64_t address = reinterpret_cast<uint64_t>(pAddress);
            const auto found = g_immediateSubmitSymbols.find(address);
            if (found != g_immediateSubmitSymbols.end())
            {
                return found->second;
            }

            const HANDLE process = GetCurrentProcess();
            if (!g_bImmediateSubmitSymbolsInitialized)
            {
                g_bImmediateSubmitSymbolsInitialized = true;
                SymSetOptions(SymGetOptions() | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_NO_PROMPTS |
                              SYMOPT_FAIL_CRITICAL_ERRORS);
                // 実行ファイルの置き場だけを探す（シンボルサーバーへ問い合わせない）
                char searchPath[MAX_PATH] = {};
                const DWORD pathLength = GetModuleFileNameA(nullptr, searchPath, MAX_PATH);
                for (DWORD index = pathLength; index > 0; --index)
                {
                    if (searchPath[index - 1] == '\\' || searchPath[index - 1] == '/')
                    {
                        searchPath[index - 1] = '\0';
                        break;
                    }
                }
                g_bImmediateSubmitSymbolsAvailable = SymInitialize(process, searchPath, TRUE) != FALSE;
            }

            ImmediateSubmitSymbol symbol;
            if (g_bImmediateSubmitSymbolsAvailable)
            {
                alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512] = {};
                SYMBOL_INFO *pInfo = reinterpret_cast<SYMBOL_INFO *>(buffer);
                pInfo->SizeOfStruct = sizeof(SYMBOL_INFO);
                pInfo->MaxNameLen = 511;
                DWORD64 displacement = 0;
                // 戻り先は呼び出しの次の命令なので、1 つ前のバイトで呼び出しの命令を含む関数を引く
                if (SymFromAddr(process, address - 1, &displacement, pInfo) != FALSE)
                {
                    symbol.Name = ShortenImmediateSubmitSymbol(pInfo->Name);
                    symbol.bInternal = std::strncmp(pInfo->Name, "NorvesLib::RHI::", 16) == 0 ||
                                       std::strncmp(pInfo->Name, "std::", 5) == 0;
                }
            }
            if (symbol.Name.empty())
            {
                char text[64] = {};
                HMODULE module = nullptr;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(pAddress),
                                       &module) &&
                    module != nullptr)
                {
                    std::snprintf(text, sizeof(text), "rva_0x%llX",
                                  static_cast<unsigned long long>(address - reinterpret_cast<uint64_t>(module)));
                }
                else
                {
                    std::snprintf(text, sizeof(text), "addr_0x%llX", static_cast<unsigned long long>(address));
                }
                symbol.Name = String(text);
            }
            ImmediateSubmitSymbol &stored = g_immediateSubmitSymbols[address];
            stored = symbol;
            return stored;
        }

        const char *GetImmediateSubmitThreadName(const Thread::Thread::ThreadId &threadId)
        {
            const bool bRender = g_bImmediateSubmitRenderThreadKnown && threadId == g_immediateSubmitRenderThread;
            const bool bMain = g_bImmediateSubmitMainThreadKnown && threadId == g_immediateSubmitMainThread;
            if (bRender && bMain)
            {
                return "main_render";
            }
            if (bRender)
            {
                return "render";
            }
            if (bMain)
            {
                return "main";
            }
            return "other";
        }

        void RecordImmediateSubmit(void *const *pFrames, uint32_t frameCount, double lockWaitMs, double gpuWaitMs)
        {
            const uint64_t frame = g_immediateSubmitFrame.load(std::memory_order_relaxed);
            const Thread::Thread::ThreadId self = Thread::Thread::GetCurrentThreadId();
            ::NorvesLib::Thread::ScopedLock lock(g_immediateSubmitMutex);

            String via;
            String caller;
            for (uint32_t index = 0; index < frameCount; ++index)
            {
                const ImmediateSubmitSymbol &symbol = ResolveImmediateSubmitSymbol(pFrames[index]);
                if (index == 0)
                {
                    via = symbol.Name;
                }
                if (!symbol.bInternal)
                {
                    caller = symbol.Name;
                    break;
                }
            }
            if (via.empty())
            {
                via = String("unknown");
            }
            if (caller.empty())
            {
                caller = String("unknown");
            }

            ImmediateSubmitCallerStats *pStats = nullptr;
            for (ImmediateSubmitCallerStats &stats : g_immediateSubmitStats)
            {
                if (stats.ThreadId == self && stats.Caller == caller && stats.Via == via)
                {
                    pStats = &stats;
                    break;
                }
            }
            if (pStats == nullptr)
            {
                ImmediateSubmitCallerStats created;
                created.Via = via;
                created.Caller = caller;
                created.ThreadId = self;
                created.Frames = 1;
                created.FirstFrame = frame;
                created.LastFrame = frame;
                g_immediateSubmitStats.push_back(created);
                pStats = &g_immediateSubmitStats.back();
            }
            else if (pStats->LastFrame != frame)
            {
                ++pStats->Frames;
                pStats->LastFrame = frame;
                pStats->CountInLastFrame = 0;
            }
            ++pStats->Count;
            ++pStats->CountInLastFrame;
            pStats->MaxPerFrame = std::max(pStats->MaxPerFrame, pStats->CountInLastFrame);
            pStats->LockWaitMs += lockWaitMs;
            pStats->GpuWaitMs += gpuWaitMs;
            pStats->MaxGpuWaitMs = std::max(pStats->MaxGpuWaitMs, gpuWaitMs);
        }

        void NoteImmediateSubmitMainThread()
        {
            ::NorvesLib::Thread::ScopedLock lock(g_immediateSubmitMutex);
            if (!g_bImmediateSubmitMainThreadKnown)
            {
                g_immediateSubmitMainThread = Thread::Thread::GetCurrentThreadId();
                g_bImmediateSubmitMainThreadKnown = true;
            }
        }

        void AdvanceImmediateSubmitFrame()
        {
            const Thread::Thread::ThreadId self = Thread::Thread::GetCurrentThreadId();
            g_immediateSubmitFrame.fetch_add(1, std::memory_order_relaxed);
            ::NorvesLib::Thread::ScopedLock lock(g_immediateSubmitMutex);
            g_immediateSubmitRenderThread = self;
            g_bImmediateSubmitRenderThreadKnown = true;
        }
#endif // NORVES_ENABLE_STATS

    }

    // 単発の提出の呼び出し元ごとの集計をログへ出す（撮影・計測の終わりに ApplicationProcessor が呼ぶ）。
    // 1 行目からは呼び出し元ごとに IMMEDIATE_SUBMIT、最後に合計の IMMEDIATE_SUBMIT_SUMMARY。Release では何も出さない。
    void LogVulkanImmediateSubmitSummary()
    {
#if NORVES_ENABLE_STATS
        ::NorvesLib::Thread::ScopedLock lock(g_immediateSubmitMutex);
        uint64_t totalCount = 0;
        double totalLockWaitMs = 0.0;
        double totalGpuWaitMs = 0.0;
        for (const ImmediateSubmitCallerStats &stats : g_immediateSubmitStats)
        {
            NORVES_LOG_INFO("VulkanDevice",
                            "IMMEDIATE_SUBMIT caller=%s thread=%s count=%llu max_per_frame=%llu via=%s frames=%llu "
                            "first_frame=%llu last_frame=%llu lock_wait_ms=%.3f gpu_wait_ms=%.3f max_gpu_wait_ms=%.3f",
                            stats.Caller.c_str(),
                            GetImmediateSubmitThreadName(stats.ThreadId),
                            static_cast<unsigned long long>(stats.Count),
                            static_cast<unsigned long long>(stats.MaxPerFrame),
                            stats.Via.c_str(),
                            static_cast<unsigned long long>(stats.Frames),
                            static_cast<unsigned long long>(stats.FirstFrame),
                            static_cast<unsigned long long>(stats.LastFrame),
                            stats.LockWaitMs,
                            stats.GpuWaitMs,
                            stats.MaxGpuWaitMs);
            totalCount += stats.Count;
            totalLockWaitMs += stats.LockWaitMs;
            totalGpuWaitMs += stats.GpuWaitMs;
        }
        NORVES_LOG_INFO("VulkanDevice",
                        "IMMEDIATE_SUBMIT_SUMMARY count=%llu callers=%llu frame=%llu lock_wait_ms=%.3f gpu_wait_ms=%.3f",
                        static_cast<unsigned long long>(totalCount),
                        static_cast<unsigned long long>(g_immediateSubmitStats.size()),
                        static_cast<unsigned long long>(g_immediateSubmitFrame.load(std::memory_order_relaxed)),
                        totalLockWaitMs,
                        totalGpuWaitMs);
#endif
    }

    void ReleaseDeferredVulkanTextureUpdateStagingResourcesForDevice(vk::Device device) noexcept;

    void InjectVulkanSingleTimeCommandEndFailureForTesting(IDevice *device) noexcept
    {
        ArmVulkanSingleTimeCommandFailureForTesting(
            device, SingleTimeCommandFailurePointForTesting::End);
    }

    void InjectVulkanSingleTimeCommandSubmitFailureForTesting(IDevice *device) noexcept
    {
        ArmVulkanSingleTimeCommandFailureForTesting(
            device, SingleTimeCommandFailurePointForTesting::Submit);
    }

    void InjectVulkanSingleTimeCommandWaitFailureForTesting(IDevice *device) noexcept
    {
        ArmVulkanSingleTimeCommandFailureForTesting(
            device, SingleTimeCommandFailurePointForTesting::Wait);
    }

    void InjectVulkanSingleTimeCommandWaitAndFallbackFailureForTesting(IDevice *device) noexcept
    {
        ArmVulkanSingleTimeCommandFailureForTesting(
            device, SingleTimeCommandFailurePointForTesting::WaitAndFallback);
    }

    void ClearVulkanSingleTimeCommandFailureForTesting(IDevice *device) noexcept
    {
        VulkanDevice *vulkanDevice = dynamic_cast<VulkanDevice *>(device);
        if (g_testFailureDevice == vulkanDevice)
        {
            g_testFailureDevice = nullptr;
            g_testFailurePoint = SingleTimeCommandFailurePointForTesting::None;
        }
    }

    uint32_t GetVulkanSingleTimeCommandFailureHitCountForTesting(IDevice *device) noexcept
    {
        const VulkanDevice *vulkanDevice = dynamic_cast<VulkanDevice *>(device);
        return g_lastTestFailureDevice == vulkanDevice ? g_testFailureHitCount : 0;
    }

    void InjectVulkanDeviceWaitIdleFailuresForTesting(IDevice *device, uint32_t failureCount) noexcept
    {
        g_waitIdleFailureDevice = dynamic_cast<VulkanDevice *>(device);
        g_waitIdleFailuresRemaining = failureCount;
        g_lastWaitIdleFailureDevice = g_waitIdleFailureDevice;
        g_waitIdleFailureHitCount = 0;
    }

    uint32_t GetVulkanDeviceWaitIdleFailureHitCountForTesting(IDevice *device) noexcept
    {
        const VulkanDevice *vulkanDevice = dynamic_cast<VulkanDevice *>(device);
        return g_lastWaitIdleFailureDevice == vulkanDevice ? g_waitIdleFailureHitCount : 0;
    }

    TSharedPtr<VulkanDevice> AcquireVulkanDeviceOwnerForDeferredTextureUpdate(VulkanDevice *device) noexcept
    {
        return FindVulkanDeviceOwner(device);
    }

    void BeginVulkanValidationErrorCaptureForTesting() noexcept
    {
        g_validationErrorCaptureHitCount.store(0, std::memory_order_relaxed);
        g_validationErrorCaptureActive.store(true, std::memory_order_release);
    }

    void EndVulkanValidationErrorCaptureForTesting() noexcept
    {
        g_validationErrorCaptureActive.store(false, std::memory_order_release);
    }

    void ResetVulkanValidationErrorCaptureForTesting() noexcept
    {
        g_validationErrorCaptureHitCount.store(0, std::memory_order_relaxed);
    }

    uint32_t GetVulkanValidationErrorCaptureHitCountForTesting() noexcept
    {
        return g_validationErrorCaptureHitCount.load(std::memory_order_relaxed);
    }

    uint64_t GetVulkanDeviceWaitIdleCallCountForTesting() noexcept
    {
        // vkDeviceWaitIdle に加えて、単発コマンドの完了待ち（vkQueueWaitIdle）も数える
        return g_waitIdleCallCount.load(std::memory_order_relaxed) +
               g_queueWaitIdleCallCount.load(std::memory_order_relaxed);
    }

    uint32_t GetVulkanSafeDeviceTeardownLeakCountForTesting() noexcept
    {
        return g_safeDeviceTeardownLeakCount.load(std::memory_order_relaxed);
    }

    bool TriggerVulkanDeviceTeardownWaitFailureForTesting(::NorvesLib::RHI::DevicePtr &device) noexcept
    {
        VulkanDevice *vulkanDevice = dynamic_cast<VulkanDevice *>(device.get());
        if (vulkanDevice == nullptr)
        {
            return false;
        }

        const uint32_t failureHitCountBefore = g_testFailureHitCount;
        vk::CommandBuffer commandBuffer;
        try
        {
            commandBuffer = vulkanDevice->BeginSingleTimeCommands();
        }
        catch (...)
        {
            return false;
        }

        InjectVulkanSingleTimeCommandWaitAndFallbackFailureForTesting(device.get());
        bool bEndThrew = false;
        try
        {
            vulkanDevice->EndSingleTimeCommands(commandBuffer);
        }
        catch (...)
        {
            bEndThrew = true;
        }
        ClearVulkanSingleTimeCommandFailureForTesting(device.get());
        if (!bEndThrew)
        {
            std::cerr << "teardown test setup failed: EndSingleTimeCommands did not throw\n";
            return false;
        }
        if (g_lastTestFailureDevice != vulkanDevice || g_testFailureHitCount != failureHitCountBefore + 1)
        {
            std::cerr << "teardown test setup failed: wait-failure hook count before=" << failureHitCountBefore
                      << " after=" << g_testFailureHitCount << '\n';
            return false;
        }

        const uint32_t protectedTeardownCountBefore = GetVulkanSafeDeviceTeardownLeakCountForTesting();
        InjectVulkanDeviceWaitIdleFailuresForTesting(device.get(), 1);
        device.reset();
        const uint32_t protectedTeardownCountAfter = GetVulkanSafeDeviceTeardownLeakCountForTesting();
        if (device || protectedTeardownCountAfter != protectedTeardownCountBefore + 1)
        {
            std::cerr << "teardown test failed: protected-count before=" << protectedTeardownCountBefore
                      << " after=" << protectedTeardownCountAfter << '\n';
            return false;
        }
        return true;
    }

    bool SubmitVulkanValidationErrorForTesting(IDevice *device) noexcept
    {
        VulkanDevice *vulkanDevice = dynamic_cast<VulkanDevice *>(device);
        if (vulkanDevice == nullptr || !vulkanDevice->GetVkInstance())
        {
            return false;
        }

        const auto submitMessage = VULKAN_HPP_DEFAULT_DISPATCHER.vkSubmitDebugUtilsMessageEXT;
        if (submitMessage == nullptr)
        {
            return false;
        }

        VkDebugUtilsMessengerCallbackDataEXT callbackData{};
        callbackData.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT;
        callbackData.pMessageIdName = "RHITextureUpdateVulkanTest";
        callbackData.messageIdNumber = 13;
        callbackData.pMessage = "検証コールバック捕捉の自己検査";
        submitMessage(
            static_cast<VkInstance>(vulkanDevice->GetVkInstance()),
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
            &callbackData);
        return true;
    }

    void BeginVulkanTextureUpdateSyncScopeForTesting(vk::Device device) noexcept
    {
        g_textureUpdateSyncScopeDevice = device;
        g_textureUpdateLayoutRollbackRequested = false;
        g_textureUpdateStagingDeferralRequested = false;
    }

    void RegisterVulkanTextureUpdateStagingResourcesForTesting(
        vk::Device device,
        vk::Buffer buffer,
        vk::DeviceMemory memory) noexcept
    {
        g_registeredTextureUpdateStagingDevice = device;
        g_registeredTextureUpdateStagingBuffer = buffer;
        g_registeredTextureUpdateStagingMemory = memory;
    }

    bool ConsumeVulkanTextureUpdateLayoutRollbackForTesting() noexcept
    {
        const bool bRequested = g_textureUpdateLayoutRollbackRequested;
        g_textureUpdateLayoutRollbackRequested = false;
        return bRequested;
    }

    bool ConsumeVulkanTextureUpdateStagingDeferralForTesting() noexcept
    {
        const bool bRequested = g_textureUpdateStagingDeferralRequested;
        g_textureUpdateStagingDeferralRequested = false;
        return bRequested;
    }

    void EndVulkanTextureUpdateSyncScopeForTesting() noexcept
    {
        g_textureUpdateSyncScopeDevice = nullptr;
        g_registeredTextureUpdateStagingDevice = nullptr;
        g_registeredTextureUpdateStagingBuffer = nullptr;
        g_registeredTextureUpdateStagingMemory = nullptr;
        g_textureUpdateLayoutRollbackRequested = false;
        g_textureUpdateStagingDeferralRequested = false;
    }

    // 明示的なusing宣言（グローバル名前空間から参照）
    using ::NorvesLib::Core::Container::DynamicPointerCast;
    using ::NorvesLib::Core::Container::FixedArray;
    using ::NorvesLib::Core::Container::MakeUnique;
    using ::NorvesLib::Core::Container::MakeShared;
    using ::NorvesLib::Core::Container::String;
    using ::NorvesLib::Core::Container::StringBuilder;
    using ::NorvesLib::Core::Container::StaticPointerCast;
    using ::NorvesLib::Core::Container::TSharedPtr;
    using ::NorvesLib::Core::Container::TWeakPtr;
    using ::NorvesLib::Core::Container::UnorderedMap;
    using ::NorvesLib::Core::Container::VariableArray;

    namespace
    {
        VkResult WaitIdleWithoutResultCheck(vk::Device device, const char* context) noexcept
        {
            if (!device)
            {
                return VK_SUCCESS;
            }

            const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkDeviceWaitIdle(static_cast<VkDevice>(device));
            if (result != VK_SUCCESS)
            {
                try
                {
                    NORVES_LOG_ERROR("Vulkan", "vkDeviceWaitIdle failed context=%s result=%d", context, static_cast<int32_t>(result));
                }
                catch (...)
                {
                    // ログの失敗で待機結果の伝達を止めない。
                }
            }
            return result;
        }

        vk::BuildAccelerationStructureFlagsKHR ToVkAccelerationStructureBuildFlags(
            const AccelerationStructureDesc& desc)
        {
            vk::BuildAccelerationStructureFlagsKHR flags =
                desc.preferFastBuild
                    ? vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastBuild
                    : vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace;
            if (desc.allowUpdate)
            {
                flags |= vk::BuildAccelerationStructureFlagBitsKHR::eAllowUpdate;
            }
            if (desc.allowCompaction)
            {
                flags |= vk::BuildAccelerationStructureFlagBitsKHR::eAllowCompaction;
            }
            return flags;
        }

        vk::AccelerationStructureGeometryKHR MakeAccelerationStructureCapacityGeometry(
            const AccelerationStructureGeometryCapacityDesc& capacity)
        {
            vk::AccelerationStructureGeometryKHR geometry{};
            if (capacity.type == AccelerationStructureGeometryType::Triangles)
            {
                vk::AccelerationStructureGeometryTrianglesDataKHR triangles{};
                triangles.vertexFormat = vk::Format::eR32G32B32Sfloat;
                triangles.vertexStride = 12;
                const uint64_t maxVertex = static_cast<uint64_t>(capacity.maxPrimitiveCount) * 3u - 1u;
                triangles.maxVertex = static_cast<uint32_t>(
                    std::min<uint64_t>(maxVertex, std::numeric_limits<uint32_t>::max()));
                triangles.indexType = vk::IndexType::eUint32;
                geometry.geometryType = vk::GeometryTypeKHR::eTriangles;
                geometry.geometry.triangles = triangles;
            }
            else
            {
                vk::AccelerationStructureGeometryAabbsDataKHR aabbs{};
                aabbs.stride = 24;
                geometry.geometryType = vk::GeometryTypeKHR::eAabbs;
                geometry.geometry.aabbs = aabbs;
            }

            if (capacity.opaque)
            {
                geometry.flags = vk::GeometryFlagBitsKHR::eOpaque;
            }
            return geometry;
        }
    }

    VulkanAccelerationStructure::VulkanAccelerationStructure(
        TSharedPtr<VulkanDevice> device,
        const AccelerationStructureDesc& desc)
        : m_device(device), m_desc(desc)
    {
        if (!m_device || !m_device->GetCapabilities().RayTracing.bAccelerationStructure ||
            !m_device->GetCapabilities().bBufferDeviceAddress || !IsValidAccelerationStructureDesc(m_desc))
        {
            throw std::invalid_argument("Vulkan加速構造の記述子またはデバイス能力が無効です");
        }

        VariableArray<vk::AccelerationStructureGeometryKHR> capacityGeometries;
        VariableArray<uint32_t> maxPrimitiveCounts;
        if (m_desc.type == AccelerationStructureType::BottomLevel)
        {
            for (const AccelerationStructureGeometryCapacityDesc& capacity : m_desc.geometryCapacities)
            {
                capacityGeometries.push_back(MakeAccelerationStructureCapacityGeometry(capacity));
                maxPrimitiveCounts.push_back(capacity.maxPrimitiveCount);
            }
        }
        else
        {
            vk::AccelerationStructureGeometryKHR instancesGeometry{};
            vk::AccelerationStructureGeometryInstancesDataKHR instancesData{};
            instancesData.arrayOfPointers = VK_FALSE;
            instancesGeometry.geometryType = vk::GeometryTypeKHR::eInstances;
            instancesGeometry.geometry.instances = instancesData;
            capacityGeometries.push_back(instancesGeometry);
            maxPrimitiveCounts.push_back(m_desc.maxInstanceCount);
        }

        vk::AccelerationStructureBuildGeometryInfoKHR buildInfo{};
        buildInfo.type = m_desc.type == AccelerationStructureType::BottomLevel
            ? vk::AccelerationStructureTypeKHR::eBottomLevel
            : vk::AccelerationStructureTypeKHR::eTopLevel;
        buildInfo.flags = ToVkAccelerationStructureBuildFlags(m_desc);
        buildInfo.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
        buildInfo.geometryCount = static_cast<uint32_t>(capacityGeometries.size());
        buildInfo.pGeometries = capacityGeometries.data();

        vk::AccelerationStructureBuildSizesInfoKHR buildSizes{};
        m_device->GetVkDevice().getAccelerationStructureBuildSizesKHR(
            vk::AccelerationStructureBuildTypeKHR::eDevice,
            &buildInfo,
            maxPrimitiveCounts.data(),
            &buildSizes);
        if (buildSizes.accelerationStructureSize == 0 || buildSizes.buildScratchSize == 0)
        {
            throw std::runtime_error("Vulkan加速構造の容量を計算できませんでした");
        }

        m_size = buildSizes.accelerationStructureSize;
        m_buildScratchSize = buildSizes.buildScratchSize;
        BufferDesc storageDesc;
        storageDesc.Size = m_size;
        storageDesc.Usage = ResourceUsage::StorageBuffer | ResourceUsage::BufferDeviceAddress;
        storageDesc.DebugName = m_desc.type == AccelerationStructureType::BottomLevel
            ? "VulkanAccelerationStructure.BLAS.Storage"
            : "VulkanAccelerationStructure.TLAS.Storage";
        m_storageBuffer = MakeShared<VulkanBuffer>(
            m_device,
            storageDesc,
            vk::BufferUsageFlagBits::eAccelerationStructureStorageKHR);

        vk::AccelerationStructureCreateInfoKHR createInfo{};
        createInfo.buffer = m_storageBuffer->GetVkBuffer();
        createInfo.size = m_size;
        createInfo.type = buildInfo.type;
        auto createResult = m_device->GetVkDevice().createAccelerationStructureKHR(createInfo);
        if (createResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("Vulkan加速構造リソースを作成できませんでした");
        }
        m_accelerationStructure = createResult.value;

        vk::AccelerationStructureDeviceAddressInfoKHR addressInfo{};
        addressInfo.accelerationStructure = m_accelerationStructure;
        m_deviceAddress = m_device->GetVkDevice().getAccelerationStructureAddressKHR(addressInfo);
        if (m_deviceAddress == 0)
        {
            m_device->GetVkDevice().destroyAccelerationStructureKHR(m_accelerationStructure);
            m_accelerationStructure = nullptr;
            throw std::runtime_error("Vulkan加速構造のdevice addressを取得できませんでした");
        }
    }

    VulkanAccelerationStructure::~VulkanAccelerationStructure()
    {
        // 構造を先に列へ移す。下のバッファはメンバの破棄で後から列へ積まれるので、構造の後に破棄される
        if (m_device && m_accelerationStructure)
        {
            m_device->DeferDestroy(m_accelerationStructure);
            m_accelerationStructure = nullptr;
        }
    }

    bool VulkanAccelerationStructure::MakeBottomLevelGeometries(
        const AccelerationStructureBuildDesc& desc,
        VariableArray<vk::AccelerationStructureGeometryKHR>& outGeometries,
        VariableArray<vk::AccelerationStructureBuildRangeInfoKHR>& outRanges,
        VariableArray<BuiltGeometryShape>& outShapes,
        VariableArray<TSharedPtr<VulkanBuffer>>* outInputBuffers) const
    {
        outGeometries.clear();
        outRanges.clear();
        outShapes.clear();
        outGeometries.reserve(desc.geometries.size());
        outRanges.reserve(desc.geometries.size());
        outShapes.reserve(desc.geometries.size());
        for (const AccelerationStructureGeometryDesc& geometryDesc : desc.geometries)
        {
            vk::AccelerationStructureGeometryKHR geometry{};
            if (geometryDesc.opaque)
            {
                geometry.flags = vk::GeometryFlagBitsKHR::eOpaque;
            }
            vk::AccelerationStructureBuildRangeInfoKHR buildRange{};
            BuiltGeometryShape shape;
            if (geometryDesc.type == AccelerationStructureGeometryType::Triangles)
            {
                const AccelerationStructureTriangleGeometryDesc& triangles = geometryDesc.triangles;
                TSharedPtr<VulkanBuffer> vertexBuffer = DynamicPointerCast<VulkanBuffer>(triangles.vertexBuffer);
                TSharedPtr<VulkanBuffer> indexBuffer = DynamicPointerCast<VulkanBuffer>(triangles.indexBuffer);
                if (!vertexBuffer || vertexBuffer->m_device.get() != m_device.get() ||
                    (triangles.indexBuffer &&
                     (!indexBuffer || indexBuffer->m_device.get() != m_device.get())))
                {
                    return false;
                }

                vk::AccelerationStructureGeometryTrianglesDataKHR triangleData{};
                triangleData.vertexFormat = triangles.vertexFormat == Format::R32G32B32_FLOAT
                    ? vk::Format::eR32G32B32Sfloat
                    : vk::Format::eR32G32B32A32Sfloat;
                triangleData.vertexData.deviceAddress =
                    vertexBuffer->GetDeviceAddress() + triangles.vertexOffset;
                triangleData.vertexStride = triangles.vertexStride;
                triangleData.maxVertex = triangles.vertexCount - 1u;
                triangleData.indexType = vk::IndexType::eNoneKHR;
                if (indexBuffer)
                {
                    triangleData.indexType = triangles.indexFormat == IndexType::Uint16
                        ? vk::IndexType::eUint16
                        : vk::IndexType::eUint32;
                    triangleData.indexData.deviceAddress =
                        indexBuffer->GetDeviceAddress() + triangles.indexOffset;
                }
                geometry.geometryType = vk::GeometryTypeKHR::eTriangles;
                geometry.geometry.triangles = triangleData;
                buildRange.primitiveCount = indexBuffer
                    ? triangles.indexCount / 3u
                    : triangles.vertexCount / 3u;

                shape.vertexFormat = triangleData.vertexFormat;
                shape.indexType = triangleData.indexType;
                shape.maxVertex = triangleData.maxVertex;
                if (outInputBuffers)
                {
                    outInputBuffers->push_back(vertexBuffer);
                    if (indexBuffer)
                    {
                        outInputBuffers->push_back(indexBuffer);
                    }
                }
            }
            else
            {
                const AccelerationStructureAabbGeometryDesc& aabbs = geometryDesc.aabbs;
                TSharedPtr<VulkanBuffer> inputBuffer = DynamicPointerCast<VulkanBuffer>(aabbs.buffer);
                if (!inputBuffer || inputBuffer->m_device.get() != m_device.get())
                {
                    return false;
                }
                vk::AccelerationStructureGeometryAabbsDataKHR aabbData{};
                aabbData.data.deviceAddress = inputBuffer->GetDeviceAddress() + aabbs.offset;
                aabbData.stride = aabbs.stride;
                geometry.geometryType = vk::GeometryTypeKHR::eAabbs;
                geometry.geometry.aabbs = aabbData;
                buildRange.primitiveCount = aabbs.primitiveCount;
                if (outInputBuffers)
                {
                    outInputBuffers->push_back(inputBuffer);
                }
            }
            shape.geometryType = geometry.geometryType;
            shape.flags = geometry.flags;
            shape.primitiveCount = buildRange.primitiveCount;
            outGeometries.push_back(geometry);
            outRanges.push_back(buildRange);
            outShapes.push_back(shape);
        }
        return true;
    }

    bool VulkanAccelerationStructure::Build(const AccelerationStructureBuildDesc& desc)
    {
        if (desc.destination.get() != this || desc.mode != AccelerationStructureBuildMode::Build ||
            !IsValidAccelerationStructureBuildDesc(desc) || desc.type != m_desc.type)
        {
            return false;
        }

        try
        {
            VariableArray<vk::AccelerationStructureGeometryKHR> geometries;
            VariableArray<vk::AccelerationStructureBuildRangeInfoKHR> buildRanges;
            VariableArray<BuiltGeometryShape> builtShapes;
            TSharedPtr<VulkanBuffer> instanceBuffer;
            uint32_t builtInstanceCount = 0;
            if (desc.type == AccelerationStructureType::BottomLevel)
            {
                if (!MakeBottomLevelGeometries(desc, geometries, buildRanges, builtShapes, nullptr))
                {
                    return false;
                }
            }
            else
            {
                VariableArray<vk::AccelerationStructureInstanceKHR> instances;
                for (const AccelerationStructureInstanceDesc& instanceDesc : desc.instances)
                {
                    TSharedPtr<VulkanAccelerationStructure> bottomLevel =
                        DynamicPointerCast<VulkanAccelerationStructure>(instanceDesc.bottomLevel);
                    if (!bottomLevel || bottomLevel->m_device.get() != m_device.get() ||
                        bottomLevel->GetDesc().type != AccelerationStructureType::BottomLevel)
                    {
                        return false;
                    }

                    vk::AccelerationStructureInstanceKHR instance{};
                    for (uint32_t row = 0; row < 3; ++row)
                    {
                        for (uint32_t column = 0; column < 4; ++column)
                        {
                            instance.transform.matrix[row][column] = instanceDesc.transform[row * 4u + column];
                        }
                    }
                    instance.instanceCustomIndex = instanceDesc.customIndex;
                    instance.mask = instanceDesc.mask;
                    instance.instanceShaderBindingTableRecordOffset = instanceDesc.shaderBindingTableRecordOffset;
                    if (instanceDesc.disableTriangleFacingCull)
                    {
                        instance.flags = static_cast<VkGeometryInstanceFlagsKHR>(
                            vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);
                    }
                    instance.accelerationStructureReference = bottomLevel->GetDeviceAddress();
                    instances.push_back(instance);
                }

                BufferDesc instanceBufferDesc;
                instanceBufferDesc.Size = static_cast<uint64_t>(instances.size()) * sizeof(vk::AccelerationStructureInstanceKHR);
                instanceBufferDesc.Usage = ResourceUsage::StorageBuffer | ResourceUsage::BufferDeviceAddress;
                instanceBufferDesc.CPUAccessible = true;
                instanceBufferDesc.DebugName = "VulkanAccelerationStructure.Build.Instances";
                instanceBuffer = MakeShared<VulkanBuffer>(
                    m_device,
                    instanceBufferDesc,
                    vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR);
                instanceBuffer->Update(instances.data(), instanceBufferDesc.Size);

                vk::AccelerationStructureGeometryInstancesDataKHR instancesData{};
                instancesData.arrayOfPointers = VK_FALSE;
                instancesData.data.deviceAddress = instanceBuffer->GetDeviceAddress();
                vk::AccelerationStructureGeometryKHR instancesGeometry{};
                instancesGeometry.geometryType = vk::GeometryTypeKHR::eInstances;
                instancesGeometry.geometry.instances = instancesData;
                geometries.push_back(instancesGeometry);

                vk::AccelerationStructureBuildRangeInfoKHR buildRange{};
                buildRange.primitiveCount = static_cast<uint32_t>(instances.size());
                builtInstanceCount = buildRange.primitiveCount;
                buildRanges.push_back(buildRange);
            }

            vk::PhysicalDeviceAccelerationStructurePropertiesKHR accelerationStructureProperties{};
            vk::PhysicalDeviceProperties2 properties{};
            properties.pNext = &accelerationStructureProperties;
            m_device->GetVkPhysicalDevice().getProperties2(&properties);
            const uint64_t scratchAlignment = std::max<uint64_t>(
                accelerationStructureProperties.minAccelerationStructureScratchOffsetAlignment,
                1u);

            BufferDesc scratchDesc;
            scratchDesc.Size = m_buildScratchSize + scratchAlignment - 1u;
            scratchDesc.Usage = ResourceUsage::StorageBuffer | ResourceUsage::BufferDeviceAddress;
            scratchDesc.DebugName = "VulkanAccelerationStructure.Build.Scratch";
            TSharedPtr<VulkanBuffer> scratchBuffer = MakeShared<VulkanBuffer>(m_device, scratchDesc);
            const uint64_t scratchAddress = scratchBuffer->GetDeviceAddress();
            const uint64_t scratchRemainder = scratchAddress % scratchAlignment;
            const uint64_t alignedScratchAddress = scratchAddress +
                (scratchRemainder == 0 ? 0 : scratchAlignment - scratchRemainder);

            vk::AccelerationStructureBuildGeometryInfoKHR buildInfo{};
            buildInfo.type = desc.type == AccelerationStructureType::BottomLevel
                ? vk::AccelerationStructureTypeKHR::eBottomLevel
                : vk::AccelerationStructureTypeKHR::eTopLevel;
            buildInfo.flags = ToVkAccelerationStructureBuildFlags(m_desc);
            buildInfo.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
            buildInfo.dstAccelerationStructure = m_accelerationStructure;
            buildInfo.geometryCount = static_cast<uint32_t>(geometries.size());
            buildInfo.pGeometries = geometries.data();
            buildInfo.scratchData.deviceAddress = alignedScratchAddress;

            const vk::AccelerationStructureBuildRangeInfoKHR* buildRangeInfos = buildRanges.data();
            const vk::AccelerationStructureBuildRangeInfoKHR* buildRangeInfoArrays[] = {buildRangeInfos};
            vk::CommandBuffer commandBuffer = m_device->BeginSingleTimeCommands();
            commandBuffer.buildAccelerationStructuresKHR(1, &buildInfo, buildRangeInfoArrays);

            vk::MemoryBarrier accelerationStructureBarrier{};
            accelerationStructureBarrier.srcAccessMask = vk::AccessFlagBits::eAccelerationStructureWriteKHR;
            accelerationStructureBarrier.dstAccessMask = vk::AccessFlagBits::eAccelerationStructureReadKHR;
            commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR,
                vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR | vk::PipelineStageFlagBits::eComputeShader,
                {},
                1,
                &accelerationStructureBarrier,
                0,
                nullptr,
                0,
                nullptr);
            m_device->EndSingleTimeCommands(commandBuffer);
            if (desc.type == AccelerationStructureType::TopLevel)
            {
                m_lastBuiltInstanceCount = builtInstanceCount;
            }
            else
            {
                // 記録の Update が、この形と同じかを見て使う
                m_lastBuiltGeometryShapes = std::move(builtShapes);
            }
            return true;
        }
        catch (const RHI::DeviceLostError&)
        {
            throw;
        }
        catch (const std::exception& error)
        {
            NORVES_LOG_ERROR("VulkanAccelerationStructure", "加速構造の構築に失敗しました: %s", error.what());
            return false;
        }
    }

    // バリデーションレイヤー名
    const VariableArray<const char *> validationLayers = {
        "VK_LAYER_KHRONOS_validation"};

    // 必要なデバイス拡張機能（基本セット）
    const VariableArray<const char *> baseDeviceExtensions = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    namespace
    {
        // Vulkan の物理デバイスの種別を、選定の関数が見る種別にする
        RHI::PhysicalDeviceKind ToPhysicalDeviceKind(vk::PhysicalDeviceType type) noexcept
        {
            switch (type)
            {
            case vk::PhysicalDeviceType::eDiscreteGpu:
                return RHI::PhysicalDeviceKind::Discrete;
            case vk::PhysicalDeviceType::eIntegratedGpu:
                return RHI::PhysicalDeviceKind::Integrated;
            case vk::PhysicalDeviceType::eVirtualGpu:
                return RHI::PhysicalDeviceKind::Virtual;
            case vk::PhysicalDeviceType::eCpu:
                return RHI::PhysicalDeviceKind::Cpu;
            default:
                return RHI::PhysicalDeviceKind::Other;
            }
        }

        // DEVICE_LOCAL のヒープの大きさの合計（バイト）
        uint64_t SumDeviceLocalHeapBytes(const vk::PhysicalDeviceMemoryProperties &memoryProperties) noexcept
        {
            uint64_t total = 0;
            for (uint32_t i = 0; i < memoryProperties.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i)
            {
                if (memoryProperties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)
                {
                    total += memoryProperties.memoryHeaps[i].size;
                }
            }
            return total;
        }

        // 物理デバイスを指定しないときはインスタンス拡張を調べる。列挙に失敗した場合も任意拡張なしで続ける。
        bool HasOptionalExtension(const char* name, vk::PhysicalDevice device = {})
        {
            const auto enumerate = [device](uint32_t* count, VkExtensionProperties* properties)
            {
                if (device)
                {
                    return VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateDeviceExtensionProperties(device, nullptr, count, properties);
                }
                return VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateInstanceExtensionProperties(nullptr, count, properties);
            };

            VariableArray<VkExtensionProperties> properties;
            uint32_t count = 0;
            VkResult result;
            do
            {
                result = enumerate(&count, nullptr);
                if (result == VK_SUCCESS && count != 0)
                {
                    properties.resize(count);
                    result = enumerate(&count, properties.data());
                }
            } while (result == VK_INCOMPLETE);

            if (result != VK_SUCCESS)
            {
                return false;
            }
            for (uint32_t index = 0; index < count; ++index)
            {
                if (std::strcmp(properties[index].extensionName, name) == 0)
                {
                    return true;
                }
            }
            return false;
        }

        // 拡張の列挙に失敗したら、結果を例外に含めて初期化を中止する。
        Set<String> EnumerateDeviceExtensionNames(vk::PhysicalDevice device)
        {
            VariableArray<VkExtensionProperties> properties;
            uint32_t count = 0;
            VkResult result;
            do
            {
                result = VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
                if (result == VK_SUCCESS && count != 0)
                {
                    properties.resize(count);
                    result = VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateDeviceExtensionProperties(
                        device, nullptr, &count, properties.data());
                }
            } while (result == VK_INCOMPLETE);

            if (result != VK_SUCCESS)
            {
                NORVES_LOG_ERROR("VulkanDevice", "GPU_EXTENSION_ENUMERATE_FAILED result=%d デバイス拡張を列挙できませんでした",
                                 static_cast<int>(result));
                String message = "Vulkan のデバイス拡張を列挙できませんでした（";
                message += vk::to_string(static_cast<vk::Result>(result)).c_str();
                message += "）";
                throw std::runtime_error(message.c_str());
            }

            Set<String> extensions;
            for (uint32_t index = 0; index < count; ++index)
            {
                extensions.insert(String(properties[index].extensionName));
            }
            return extensions;
        }

        RayTracingFeatureAvailability QueryRayTracingAvailability(
            vk::PhysicalDevice device, uint32_t apiVersion, const Set<String> &extensions, bool bBufferDeviceAddress)
        {
            RayTracingFeatureAvailability availability;
            availability.bBufferDeviceAddress = bBufferDeviceAddress;
            availability.bAccelerationStructureExtension =
                extensions.contains(String(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME));
            availability.bDeferredHostOperationsExtension =
                extensions.contains(String(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME));
            availability.bRayQueryExtension = extensions.contains(String(VK_KHR_RAY_QUERY_EXTENSION_NAME));
            availability.bRayTracingPipelineExtension = extensions.contains(String(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME));
            if (apiVersion < VK_API_VERSION_1_2 ||
                !availability.bAccelerationStructureExtension || !availability.bDeferredHostOperationsExtension)
            {
                return availability;
            }

            vk::PhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures{};
            vk::PhysicalDeviceFeatures2 features2{};
            features2.pNext = &accelerationStructureFeatures;
            device.getFeatures2(&features2);
            availability.bAccelerationStructureFeature = accelerationStructureFeatures.accelerationStructure == VK_TRUE;

            if (availability.bRayQueryExtension)
            {
                vk::PhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{};
                features2.pNext = &rayQueryFeatures;
                device.getFeatures2(&features2);
                availability.bRayQueryFeature = rayQueryFeatures.rayQuery == VK_TRUE;
            }

            if (availability.bRayTracingPipelineExtension)
            {
                vk::PhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingPipelineFeatures{};
                features2.pNext = &rayTracingPipelineFeatures;
                device.getFeatures2(&features2);
                availability.bRayTracingPipelineFeature = rayTracingPipelineFeatures.rayTracingPipeline == VK_TRUE;
            }

            return availability;
        }

        template <size_t Capacity>
        void CopyCrashGpuText(char (&out)[Capacity], const char *text) noexcept
        {
            size_t length = 0;
            while (length + 1 < Capacity && text[length])
            {
                out[length] = text[length];
                ++length;
            }
            out[length] = '\0';
        }

        void FormatDriverVersion(uint32_t vendorId, uint32_t driverVersion, char *out, size_t size)
        {
            if (vendorId == 0x10DE)
            {
                std::snprintf(out, size, "%u.%u.%u.%u", (driverVersion >> 22) & 0x3FFu,
                              (driverVersion >> 14) & 0xFFu, (driverVersion >> 6) & 0xFFu, driverVersion & 0x3Fu);
                return;
            }
#ifdef _WIN32
            if (vendorId == 0x8086)
            {
                std::snprintf(out, size, "%u.%u", driverVersion >> 14, driverVersion & 0x3FFFu);
                return;
            }
#endif
            std::snprintf(out, size, "%u.%u.%u", driverVersion >> 22,
                          (driverVersion >> 12) & 0x3FFu, driverVersion & 0xFFFu);
        }
    } // namespace

    // ファクトリメソッド
    DevicePtr VulkanDevice::Create(const VulkanInitParams &params)
    {
        TSharedPtr<VulkanDevice> device = MakeShared<VulkanDevice>(params);
        RegisterVulkanDeviceOwner(device);
        return StaticPointerCast<IDevice>(device);
    }

    // コンストラクタ
    VulkanDevice::VulkanDevice(const VulkanInitParams &params)
        : m_pipelineCachePath(params.PipelineCachePath),
          m_bValidationEnabled(params.bEnableValidation),
          m_preferredPhysicalDeviceIndex(params.PreferredDevice),
          m_bAllowIntegratedPhysicalDevice(params.bAllowIntegrated),
          m_capabilityOverrides(params.Overrides)
    {
#if NORVES_ENABLE_STATS
        // デバイスを作ったスレッドを単発の提出の集計で main と呼ぶ
        NoteImmediateSubmitMainThread();
#endif
        // Dynamic dispatcherの初期化（Vulkan SDKからvkGetInstanceProcAddrを直接使用）
        VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr);

        CreateInstance();

        // 検証レイヤーが入ったかを撮影の検査が照らせるよう、インスタンスを作った後に 1 行出す
        if (m_bValidationEnabled)
        {
            NORVES_LOG_INFO("VulkanDevice", "VALIDATION_LAYER enabled layer=VK_LAYER_KHRONOS_validation");
            SetupDebugMessenger();
        }
        else
        {
            NORVES_LOG_INFO("VulkanDevice", "VALIDATION_LAYER disabled");
        }
        PickPhysicalDevice();
        CreateLogicalDevice();
        const auto filterState = Core::Platform::ReinstallCrashUnhandledExceptionFilter();
        if (filterState == Core::Platform::CrashFilterState::Restored)
        {
            NORVES_LOG_WARNING("VulkanDevice", "CRASH_FILTER_RESTORED 未処理例外フィルタが置き換えられていたので設定し直しました");
        }
        else if (filterState == Core::Platform::CrashFilterState::Kept)
        {
            NORVES_LOG_INFO("VulkanDevice", "CRASH_FILTER_KEPT 未処理例外フィルタは変更されていませんでした");
        }

        try
        {
            CreatePipelineCache();
#if NORVES_BUILD_DEVELOPMENT
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
            const char* forcedDeviceLostValue = std::getenv("NORVESLIB_FORCE_DEVICE_LOST");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
            if (forcedDeviceLostValue && forcedDeviceLostValue[0] != '\0')
            {
                ForcedDeviceLostPoint point = ForcedDeviceLostPoint::None;
                if (std::strcmp(forcedDeviceLostValue, "submit") == 0)
                {
                    point = ForcedDeviceLostPoint::Submit;
                }
                else if (std::strcmp(forcedDeviceLostValue, "acquire") == 0)
                {
                    point = ForcedDeviceLostPoint::Acquire;
                }

                if (point != ForcedDeviceLostPoint::None)
                {
                    m_forcedDeviceLostPoint.Store(point);
                    NORVES_LOG_WARNING("Vulkan", "DEVICE_LOST_INJECTION armed point=%s", forcedDeviceLostValue);
                }
                else
                {
                    NORVES_LOG_WARNING("Vulkan", "DEVICE_LOST_INJECTION ignored value=%s", forcedDeviceLostValue);
                }
            }
#endif
#if defined(VK_EXT_device_address_binding_report)
            if (m_bValidationEnabled &&
                m_addressBindingReportFeatures.reportAddressBinding == VK_TRUE)
            {
                SetupAddressBindingDebugMessenger();
                if (m_addressBindingDebugMessenger)
                {
                    InitializeAddressBindingDiagnostics();
                }
            }
#endif
            m_ResourceAllocator = MakeUnique<VulkanGPUResourceAllocator>(this);
            InitFormatMaps();
            DetectCapabilities();
        }
        catch (...)
        {
            if (m_pipelineCache)
            {
                m_device.destroyPipelineCache(m_pipelineCache);
            }
            throw;
        }
    }

    // デストラクタ
    VulkanDevice::~VulkanDevice()
    {
        // 鍵で持ち続けた物を先に手放す（破棄は遅らせる破棄の列へ積まれ、下の待ちの後に空ける）
        ReleaseObjectCache();
        UnregisterVulkanDeviceOwner(this);
        VkResult waitResult = VK_SUCCESS;
        if (m_device)
        {
            waitResult = WaitIdleInternal();
            if (waitResult != VK_ERROR_DEVICE_LOST)
            {
                try
                {
                    SavePipelineCache(PipelineCacheSavePolicy::Always);
                }
                catch (...)
                {
                    // 保存で例外が出てもデバイスの終了処理を続ける。
                }
            }
        }

        if (m_device && waitResult != VK_SUCCESS && waitResult != VK_ERROR_DEVICE_LOST)
        {
            NORVES_LOG_ERROR(
                "VulkanDevice",
                "Device teardown deferred after vkDeviceWaitIdle failure result=%d",
                static_cast<int32_t>(waitResult));
#if defined(VK_EXT_device_address_binding_report)
            ShutdownAddressBindingDiagnostics();
            if (m_addressBindingDebugMessenger)
            {
                m_instance.destroyDebugUtilsMessengerEXT(m_addressBindingDebugMessenger);
            }
#endif
            if (m_debugMessenger)
            {
                m_instance.destroyDebugUtilsMessengerEXT(m_debugMessenger);
            }

            // 待機を確認できないため、GPUが参照し得る資源群を意図的に保持する。
            // 共有のレイアウトはハンドルを破棄せずに切り離してからキャッシュを空ける（メンバの破棄の順では
            // 遅らせる破棄の列が先に消えるので、キャッシュに残ったレイアウトが消えた列へ触らないようにする）
            ReleaseSharedDescriptorLayouts(false);
            m_ResourceAllocator.release();
            g_safeDeviceTeardownLeakCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        m_ResourceAllocator.reset();

        // sparse の結び付け用セマフォを破棄（WaitIdle の後なので使用中ではない）
        if (m_sparseBindTimeline)
        {
            m_device.destroySemaphore(m_sparseBindTimeline);
            m_sparseBindTimeline = nullptr;
        }
        if (m_renderTimeline)
        {
            m_device.destroySemaphore(m_renderTimeline);
            m_renderTimeline = nullptr;
        }

        // 単発コマンド用のコマンドプールを破棄
        for (const SingleTimePoolEntry &entry : m_singleTimePools)
        {
            m_device.destroyCommandPool(entry.Pool);
        }
        m_singleTimePools.clear();

        // 共有のディスクリプタセットレイアウトを破棄の列へ渡す（WaitIdle の後なので使用中ではない）
        ReleaseSharedDescriptorLayouts(true);

        // 遅らせた破棄の残りを空ける（WaitIdle の後なので使用中ではない）
        DrainDeferredDestroyQueue("DeviceDestroy");

        if (m_pipelineCache)
        {
            m_device.destroyPipelineCache(m_pipelineCache);
            m_pipelineCache = nullptr;
        }

        // デバイスを破棄
        if (m_device)
        {
            m_device.destroy();
        }

#if defined(VK_EXT_device_address_binding_report)
        ShutdownAddressBindingDiagnostics();
        if (m_addressBindingDebugMessenger)
        {
            m_instance.destroyDebugUtilsMessengerEXT(m_addressBindingDebugMessenger);
        }
#endif

        // デバッグメッセンジャーを破棄
        if (m_debugMessenger)
        {
            m_instance.destroyDebugUtilsMessengerEXT(m_debugMessenger);
        }

        // インスタンスを破棄
        if (m_instance)
        {
            m_instance.destroy();
        }
    }

    void VulkanDevice::CreatePipelineCache()
    {
        if (m_pipelineCachePath.empty())
        {
            NORVES_LOG_INFO("VulkanDevice", "PIPELINE_CACHE_LOAD result=disabled 保存先が無いので VkPipelineCache を使いません");
            return;
        }

        // 保存の途中でプロセスが終了したときに残る一時ファイルを、読み込み前に片付ける。
        try
        {
            const auto directory = Core::Platform::GetParentPath(m_pipelineCachePath);
            if (!directory.empty())
            {
                const uint32_t removed = Core::Platform::CleanupAtomicWriteTemporaries(directory);
                if (removed > 0)
                {
                    NORVES_LOG_INFO("VulkanDevice",
                        "PIPELINE_CACHE_CLEANUP removed=%u 書きかけの一時ファイルを片付けました", removed);
                }
            }
        }
        catch (const std::exception&)
        {
            NORVES_LOG_WARNING("VulkanDevice",
                "PIPELINE_CACHE_CLEANUP result=failed reason=exception 書きかけの一時ファイルの片付け中に例外が発生しました");
        }

        if (TryLoadPipelineCache())
        {
            return;
        }

        // キャッシュの同期はドライバに任せる。
        const vk::PipelineCacheCreateInfo createInfo{};
        vk::PipelineCache cache{};
        const vk::Result result = m_device.createPipelineCache(&createInfo, nullptr, &cache);
        if (result == vk::Result::eSuccess)
        {
            m_pipelineCache = cache;
        }
        else
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_CREATE result=failed reason=create_empty vk_result=%d 空のキャッシュを作成できませんでした",
                static_cast<int32_t>(result));
        }
    }

    bool VulkanDevice::TryLoadPipelineCache()
    {
        VariableArray<uint8_t> bytes;
        Core::Platform::FileOperationResult readResult;
        try
        {
            readResult = Core::Platform::ReadFileBytes(m_pipelineCachePath, bytes, MaxPipelineCacheFileSize);
        }
        catch (const std::exception &)
        {
            NORVES_LOG_WARNING("VulkanDevice",
                "PIPELINE_CACHE_LOAD result=rejected reason=exception キャッシュの読み込み中に例外が発生しました");
            return false;
        }
        if (!readResult.bSuccess)
        {
            if (readResult.Kind == Core::Platform::FileErrorKind::NotFound)
            {
                NORVES_LOG_INFO("VulkanDevice", "PIPELINE_CACHE_LOAD result=missing キャッシュファイルがありません");
            }
            else if (readResult.Kind == Core::Platform::FileErrorKind::TooLarge)
            {
                NORVES_LOG_WARNING("VulkanDevice",
                    "PIPELINE_CACHE_LOAD result=rejected reason=file_size キャッシュファイルの大きさが読み込みの上限を超えています");
            }
            else
            {
                NORVES_LOG_WARNING("VulkanDevice",
                    "PIPELINE_CACHE_LOAD result=rejected reason=read_failed native_error=%u キャッシュファイルを読み込めませんでした",
                    readResult.NativeError);
            }
            return false;
        }

        if (const char *reason = FindPipelineCacheRejectionReason(bytes, m_deviceProperties))
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_LOAD result=rejected reason=%s キャッシュファイルの検査に失敗しました", reason);
            return false;
        }

        const vk::PipelineCacheCreateInfo createInfo{
            .initialDataSize = bytes.size() - PipelineCacheHeaderSize,
            .pInitialData = bytes.data() + PipelineCacheHeaderSize};
        vk::PipelineCache cache{};
        const vk::Result result = m_device.createPipelineCache(&createInfo, nullptr, &cache);
        if (result != vk::Result::eSuccess)
        {
            NORVES_LOG_WARNING("VulkanDevice",
                "PIPELINE_CACHE_LOAD result=rejected reason=create_with_data vk_result=%d 初期データ付きのキャッシュを作成できませんでした",
                static_cast<int32_t>(result));
            return false;
        }

        m_pipelineCache = cache;
        m_lastSavedPipelineCacheSize = createInfo.initialDataSize;
        NORVES_LOG_INFO("VulkanDevice", "PIPELINE_CACHE_LOAD result=accepted bytes=%zu キャッシュを読み込みました", m_lastSavedPipelineCacheSize);
        return true;
    }

    void VulkanDevice::SavePipelineCache(PipelineCacheSavePolicy policy)
    try
    {
        Thread::ScopedLock lock(m_pipelineCacheSaveMutex);
        if (m_pipelineCachePath.empty() || !m_pipelineCache || m_bDeviceLost.Load())
        {
            return;
        }

        size_t dataSize = 0;
        const vk::Result sizeResult = m_device.getPipelineCacheData(m_pipelineCache, &dataSize, nullptr);
        if (sizeResult != vk::Result::eSuccess)
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=query_size vk_result=%d キャッシュの大きさを取得できませんでした",
                static_cast<int32_t>(sizeResult));
            return;
        }
        if (policy == PipelineCacheSavePolicy::OnlyIfGrown && dataSize <= m_lastSavedPipelineCacheSize)
        {
            NORVES_LOG_INFO("VulkanDevice", "PIPELINE_CACHE_SAVE result=unchanged キャッシュの大きさが増えていません");
            return;
        }
        if (dataSize < VulkanPipelineCacheHeaderSize || dataSize > MaxPipelineCacheFileSize - PipelineCacheHeaderSize)
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=data_size bytes=%zu キャッシュの大きさが保存範囲外です", dataSize);
            return;
        }

        VariableArray<uint8_t> bytes(PipelineCacheHeaderSize + dataSize);
        uint8_t *header = bytes.data();
        uint8_t *data = header + PipelineCacheHeaderSize;
        const vk::Result dataResult = m_device.getPipelineCacheData(m_pipelineCache, &dataSize, data);
        if (dataResult == vk::Result::eIncomplete)
        {
            // サイズ照会の後にキャッシュが増えた場合は、全データを取得できる次の保存に任せる。
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=cache_changed キャッシュが増えたため次の保存で再取得します");
            return;
        }
        if (dataResult != vk::Result::eSuccess)
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=query_data vk_result=%d キャッシュのデータを取得できませんでした",
                static_cast<int32_t>(dataResult));
            return;
        }
        if (policy == PipelineCacheSavePolicy::OnlyIfGrown && dataSize <= m_lastSavedPipelineCacheSize)
        {
            NORVES_LOG_INFO("VulkanDevice", "PIPELINE_CACHE_SAVE result=unchanged キャッシュの大きさが増えていません");
            return;
        }
        if (dataSize < VulkanPipelineCacheHeaderSize)
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=data_size bytes=%zu キャッシュの大きさが保存範囲外です", dataSize);
            return;
        }

        WriteLittleEndian(header, PipelineCacheMagic);
        WriteLittleEndian(header + 4, PipelineCacheVersion);
        WriteLittleEndian(header + 8, m_deviceProperties.vendorID);
        WriteLittleEndian(header + 12, m_deviceProperties.deviceID);
        std::memcpy(header + 16, m_deviceProperties.pipelineCacheUUID.data(), VK_UUID_SIZE);
        WriteLittleEndian(header + 32, m_deviceProperties.driverVersion);
        WriteLittleEndian(header + 36, uint32_t{0});
        WriteLittleEndian(header + 40, static_cast<uint64_t>(dataSize));
        WriteLittleEndian(header + 48, HashPipelineCacheData(data, dataSize));

        const auto parentPath = Core::Platform::GetParentPath(m_pipelineCachePath);
        if (!parentPath.empty())
        {
            const auto result = Core::Platform::CreateDirectories(parentPath);
            if (!result.bSuccess)
            {
                NORVES_LOG_WARNING("VulkanDevice",
                    "PIPELINE_CACHE_SAVE result=failed reason=create_directories native_error=%u 保存先のディレクトリを作成できませんでした",
                    result.NativeError);
                return;
            }
        }

        const Core::Container::Span<const uint8_t> fileBytes(header, PipelineCacheHeaderSize + dataSize);
        const auto writeResult = Core::Platform::WriteFileAtomic(m_pipelineCachePath, fileBytes, false);
        if (!writeResult.bSuccess)
        {
            NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=write_failed native_error=%u キャッシュファイルを書き込めませんでした",
                writeResult.NativeError);
            return;
        }

        m_lastSavedPipelineCacheSize = dataSize;
        NORVES_LOG_INFO("VulkanDevice", "PIPELINE_CACHE_SAVE result=written bytes=%zu キャッシュを保存しました", dataSize);
    }
    catch (const std::exception &)
    {
        NORVES_LOG_WARNING("VulkanDevice", "PIPELINE_CACHE_SAVE result=failed reason=exception キャッシュの保存中に例外が発生しました");
    }

#if NORVES_BUILD_DEVELOPMENT
    void VulkanDevice::NotePipelineCreateCall(PipelineKind kind) noexcept
    {
        switch (kind)
        {
        case PipelineKind::Graphics:
            m_graphicsPipelineCreationCount.FetchAdd(1, std::memory_order_relaxed);
            break;
        case PipelineKind::Compute:
            m_computePipelineCreationCount.FetchAdd(1, std::memory_order_relaxed);
            break;
        case PipelineKind::RayTracing:
            m_rayTracingPipelineCreationCount.FetchAdd(1, std::memory_order_relaxed);
            break;
        }
    }
#endif

    PipelineCreationCounts VulkanDevice::GetPipelineCreationCounts() const
    {
#if NORVES_BUILD_DEVELOPMENT
        return {
            m_graphicsPipelineCreationCount.Load(std::memory_order_relaxed),
            m_computePipelineCreationCount.Load(std::memory_order_relaxed),
            m_rayTracingPipelineCreationCount.Load(std::memory_order_relaxed)};
#else
        return {};
#endif
    }

    // Vulkanインスタンス作成
    void VulkanDevice::CreateInstance()
    {
        // バリデーションレイヤーのチェック
        if (m_bValidationEnabled && !CheckValidationLayerSupport())
        {
            throw std::runtime_error("バリデーションレイヤーが利用できません");
        }

        // アプリケーション情報
        vk::ApplicationInfo appInfo{};
        appInfo.pApplicationName = "NorvesLib Application";
        appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        appInfo.pEngineName = "NorvesLib Engine";
        appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        appInfo.apiVersion = VK_API_VERSION_1_2;

        // 各サブシステムへ供給するため、インスタンスの apiVersion を保持する
        // （appInfo.apiVersion と単一ソースに揃える）。
        m_instanceApiVersion = appInfo.apiVersion;

        // インスタンス作成情報
        auto extensions = GetRequiredExtensions();

        vk::InstanceCreateInfo createInfo{};
        createInfo.pApplicationInfo = &appInfo;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        createInfo.ppEnabledExtensionNames = extensions.data();

        // デバッグメッセンジャー情報
        vk::DebugUtilsMessengerCreateInfoEXT debugCreateInfo{};

        if (m_bValidationEnabled)
        {
            createInfo.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
            createInfo.ppEnabledLayerNames = validationLayers.data();

            // デバッグメッセンジャー情報
            debugCreateInfo.messageSeverity =
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose |
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
                vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
            debugCreateInfo.messageType =
                vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
                vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
                vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance;
            debugCreateInfo.pfnUserCallback = reinterpret_cast<vk::PFN_DebugUtilsMessengerCallbackEXT>(DebugCallback);
            debugCreateInfo.pUserData = this;

            createInfo.pNext = &debugCreateInfo;
        }
        else
        {
            createInfo.enabledLayerCount = 0;
            createInfo.pNext = nullptr;
        }

        // Vulkan-Hpp の成功時用のオーバーロードを避け、失敗時の VkResult を受け取る。
        VkInstance rawInstance = VK_NULL_HANDLE;
        const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateInstance(
            reinterpret_cast<const VkInstanceCreateInfo *>(&createInfo), nullptr, &rawInstance);
        if (result == VK_ERROR_INCOMPATIBLE_DRIVER)
        {
            // Vulkan 1.2 に対応したドライバーが無い。利用者への窓に出すため、適合する GPU が無い扱いにする。
            throw NoSuitableDeviceError("Vulkan 1.2 に対応したドライバーが見つかりません", {});
        }
        if (result != VK_SUCCESS)
        {
            String message = "Vulkan インスタンスの作成に失敗しました（";
            message += vk::to_string(static_cast<vk::Result>(result)).c_str();
            message += "）";
            throw std::runtime_error(message.c_str());
        }
        m_instance = vk::Instance(rawInstance);

        // インスタンスレベルの関数ポインタを初期化
        VULKAN_HPP_DEFAULT_DISPATCHER.init(m_instance);
    }

    // デバッグメッセンジャーのセットアップ
    void VulkanDevice::SetupDebugMessenger()
    {
        vk::DebugUtilsMessengerCreateInfoEXT createInfo{};
        createInfo.messageSeverity =
            vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose |
            vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
            vk::DebugUtilsMessageSeverityFlagBitsEXT::eError;
        createInfo.messageType =
            vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
            vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
            vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance;
        createInfo.pfnUserCallback = reinterpret_cast<vk::PFN_DebugUtilsMessengerCallbackEXT>(DebugCallback);
        createInfo.pUserData = this;

        auto result = m_instance.createDebugUtilsMessengerEXT(createInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("デバッグメッセンジャーの設定に失敗しました");
        }
        m_debugMessenger = result.value;
    }

#if defined(VK_EXT_device_address_binding_report)
    void VulkanDevice::SetupAddressBindingDebugMessenger()
    {
        vk::DebugUtilsMessengerCreateInfoEXT createInfo{};
        createInfo.messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo;
        createInfo.messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eDeviceAddressBinding;
        createInfo.pfnUserCallback = reinterpret_cast<vk::PFN_DebugUtilsMessengerCallbackEXT>(DebugCallback);
        createInfo.pUserData = this;

        auto result = m_instance.createDebugUtilsMessengerEXT(createInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("アドレスバインディングデバッグメッセンジャーの設定に失敗しました");
        }
        m_addressBindingDebugMessenger = result.value;
    }
#endif

    // 物理デバイスの選択
    // 必須の条件を満たす全部の候補から RHI::Detail::SelectPhysicalDevice で選ぶ。キューの族の索引は候補ごとに持ち、選んだ後に 1 度だけメンバへ写す。
    void VulkanDevice::PickPhysicalDevice()
    {
        // 件数と一覧を取得し、一覧が収まらなかったら件数から取り直す。
        VariableArray<VkPhysicalDevice> devices;
        uint32_t deviceCount = 0;
        VkResult result;
        do
        {
            result = VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumeratePhysicalDevices(m_instance, &deviceCount, nullptr);
            if (result == VK_SUCCESS && deviceCount != 0)
            {
                devices.resize(deviceCount);
                result = VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumeratePhysicalDevices(m_instance, &deviceCount, devices.data());
            }
        } while (result == VK_INCOMPLETE);

        if (result != VK_SUCCESS)
        {
            const String resultName(vk::to_string(static_cast<vk::Result>(result)).c_str());
            NORVES_LOG_ERROR("VulkanDevice", "GPU_ENUMERATE_FAILED result=%s", resultName.c_str());
            String message = "Vulkan の物理デバイスを列挙できませんでした（";
            message += resultName;
            message += "）";
            throw std::runtime_error(message.c_str());
        }
        devices.resize(deviceCount);

        // 候補の列と、同じ順のキューの族の索引の列を作る（ここではメンバに書かない）
        VariableArray<RHI::PhysicalDeviceCandidate> candidates;
        VariableArray<VulkanQueueFamilyIndices> candidateQueues;
        candidates.reserve(devices.size());
        candidateQueues.reserve(devices.size());
        for (vk::PhysicalDevice device : devices)
        {
            const VulkanQueueFamilyIndices queues = FindQueueFamilies(device);
            candidates.push_back(DescribePhysicalDeviceCandidate(device, queues));
            candidateQueues.push_back(queues);
        }

        RHI::DeviceSelectionCriteria criteria;
        criteria.PreferredDevice = m_preferredPhysicalDeviceIndex;
        criteria.bAllowIntegrated = m_bAllowIntegratedPhysicalDevice;
        const RHI::DeviceSelectionResult selection = RHI::Detail::SelectPhysicalDevice(candidates, criteria);

        // 適合する GPU がない場合も、例外を投げる前に候補ごとの不足を記録する。
        Core::Diagnostics::CrashGpuCandidate crashCandidates[Core::Diagnostics::CrashGpuCandidateCapacity]{};
        for (uint32_t i = 0; i < deviceCount && i < Core::Diagnostics::CrashGpuCandidateCapacity; ++i)
        {
            auto &item = crashCandidates[i];
            CopyCrashGpuText(item.DeviceName, candidates[i].Name.c_str());
            item.ApiVersion = candidates[i].ApiVersion;
            item.bSelected = static_cast<int32_t>(i) == selection.SelectedIndex;
            const String &reasons = selection.RejectReasons[i];
            if (reasons != "lower_rank" && reasons != "not_preferred")
            {
                CopyCrashGpuText(item.MissingReasons, reasons.c_str());
            }
        }
        Core::Diagnostics::PublishCrashGpuCandidates(crashCandidates, deviceCount);

        // 候補ごとに、選定結果と理由を 1 行で出す。
        for (size_t index = 0; index < candidates.size(); ++index)
        {
            [[maybe_unused]] const RHI::PhysicalDeviceCandidate &candidate = candidates[index];
            [[maybe_unused]] const String &reasons = selection.RejectReasons[index];
            [[maybe_unused]] const char *resultTag = "rejected";
            if (static_cast<int32_t>(index) == selection.SelectedIndex)
            {
                resultTag = "selected";
            }
            else if (reasons == "lower_rank" || reasons == "not_preferred")
            {
                resultTag = reasons.c_str();
            }
            NORVES_LOG_INFO("VulkanDevice",
                            "GPU_CANDIDATE index=%d name=\"%s\" type=%s vram_mib=%llu api=%u.%u.%u rt=%d result=%s reasons=%s",
                            static_cast<int>(index), candidate.Name.c_str(), RHI::Detail::ToString(candidate.Kind),
                            static_cast<unsigned long long>(candidate.DeviceLocalHeapBytes / (1024ull * 1024ull)),
                            (candidate.ApiVersion >> 22) & 0x7Fu, (candidate.ApiVersion >> 12) & 0x3FFu,
                            candidate.ApiVersion & 0xFFFu, candidate.bRayTracing ? 1 : 0, resultTag,
                            reasons.empty() ? "-" : reasons.c_str());
        }

        // --gpu=N を自動へ戻したときは、その理由を警告に出す
        if (selection.bPreferredOutOfRange)
        {
            NORVES_LOG_WARNING("VulkanDevice", "GPU_PREFERRED_IGNORED index=%d reason=out_of_range count=%d",
                               m_preferredPhysicalDeviceIndex, static_cast<int>(candidates.size()));
        }
        else if (selection.bPreferredRejected)
        {
            [[maybe_unused]] const size_t preferred = static_cast<size_t>(m_preferredPhysicalDeviceIndex);
            NORVES_LOG_WARNING("VulkanDevice", "GPU_PREFERRED_IGNORED index=%d reason=rejected reasons=%s",
                               m_preferredPhysicalDeviceIndex,
                               preferred < selection.RejectReasons.size() ? selection.RejectReasons[preferred].c_str() : "-");
        }

        if (selection.SelectedIndex < 0 || static_cast<size_t>(selection.SelectedIndex) >= devices.size())
        {
            NORVES_LOG_ERROR("VulkanDevice", "GPU_SELECT_FAILED reason=%s count=%d",
                             candidates.empty() ? "no_physical_device" : selection.Reason.c_str(),
                             static_cast<int>(candidates.size()));
            VariableArray<String> detectedNames;
            detectedNames.reserve(candidates.size());
            for (const RHI::PhysicalDeviceCandidate &candidate : candidates)
            {
                detectedNames.push_back(candidate.Name);
            }
            const char *message = candidates.empty()
                                      ? "Vulkan に対応した GPU が見つかりません"
                                      : "必須の条件（Vulkan 1.2・グラフィックスとコンピュートのキュー・swapchain・"
                                        "samplerAnisotropy）を満たす GPU が見つかりません";
            throw NoSuitableDeviceError(message, std::move(detectedNames));
        }

        const size_t selectedIndex = static_cast<size_t>(selection.SelectedIndex);
        m_selectedPhysicalDeviceIndex = selection.SelectedIndex;
        m_physicalDevice = devices[selectedIndex];

        // デバイス情報を取得
        m_deviceProperties = m_physicalDevice.getProperties();
        Core::Diagnostics::CrashGpuInfo gpuInfo{};
        CopyCrashGpuText(gpuInfo.DeviceName, m_deviceProperties.deviceName.data());
        gpuInfo.VendorId = m_deviceProperties.vendorID;
        gpuInfo.DeviceId = m_deviceProperties.deviceID;
        gpuInfo.DriverVersion = m_deviceProperties.driverVersion;
        gpuInfo.ApiVersion = m_deviceProperties.apiVersion;
        Core::Diagnostics::PublishCrashGpuInfo(gpuInfo);

        m_deviceFeatures = m_physicalDevice.getFeatures();
        m_memoryProperties = m_physicalDevice.getMemoryProperties();

        // 選んだ候補のキューの族の索引をメンバへ写す（メンバへ書くのはここだけ）
        const VulkanQueueFamilyIndices &selectedQueues = candidateQueues[selectedIndex];
        m_graphicsQueueFamilyIndex = selectedQueues.Graphics;
        m_computeQueueFamilyIndex = selectedQueues.Compute;
        m_transferQueueFamilyIndex = selectedQueues.Transfer;
        m_presentQueueFamilyIndex = selectedQueues.Present;
        m_sparseQueueFamilyIndex = selectedQueues.Sparse;

        NORVES_LOG_INFO("VulkanDevice", "GPU_SELECT index=%d reason=\"%s\"", selection.SelectedIndex,
                        selection.Reason.c_str());
    }

    // 論理デバイスの作成
    void VulkanDevice::CreateLogicalDevice()
    {
        // 重複のないキューファミリインデックスのセット
        Set<uint32_t> uniqueQueueFamilies;
        uniqueQueueFamilies.insert(m_graphicsQueueFamilyIndex);
        uniqueQueueFamilies.insert(m_presentQueueFamilyIndex);
        uniqueQueueFamilies.insert(m_computeQueueFamilyIndex);

        // 転送キューを追加
        if (m_transferQueueFamilyIndex != UINT32_MAX)
        {
            uniqueQueueFamilies.insert(m_transferQueueFamilyIndex);
        }

        // sparse の結び付け用の族（グラフィックスの族が持てば既に入っている）
        if (m_sparseQueueFamilyIndex != UINT32_MAX)
        {
            uniqueQueueFamilies.insert(m_sparseQueueFamilyIndex);
        }

        // キュー作成情報
        float queuePriority = 1.0f;
        VariableArray<vk::DeviceQueueCreateInfo> queueCreateInfos;

        for (uint32_t queueFamily : uniqueQueueFamilies)
        {
            vk::DeviceQueueCreateInfo queueCreateInfo{};
            queueCreateInfo.queueFamilyIndex = queueFamily;
            queueCreateInfo.queueCount = 1;
            queueCreateInfo.pQueuePriorities = &queuePriority;
            queueCreateInfos.push_back(queueCreateInfo);
        }

        // デバイス機能の設定（Features2チェーンを使用）
        const vk::PhysicalDeviceFeatures physicalFeatures = m_physicalDevice.getFeatures();
        vk::PhysicalDeviceFeatures2 features2{};
        features2.features.samplerAnisotropy = VK_TRUE;
        // ワイヤーフレーム用。対応しているときだけ有効にし、非対応なら線・点のパイプラインを塗りで作る。
        features2.features.fillModeNonSolid = physicalFeatures.fillModeNonSolid == VK_TRUE ? VK_TRUE : VK_FALSE;
        if (features2.features.fillModeNonSolid != VK_TRUE)
        {
            NORVES_LOG_WARNING("VulkanDevice", "GPU_FEATURE_FALLBACK feature=fillModeNonSolid 線・点の描画は塗りで描きます");
        }
        features2.features.drawIndirectFirstInstance =
            physicalFeatures.drawIndirectFirstInstance == VK_TRUE ? VK_TRUE : VK_FALSE;
        // 多重の間接描画は、物理デバイスが対応している場合だけ有効にする。
        features2.features.multiDrawIndirect =
            physicalFeatures.multiDrawIndirect == VK_TRUE ? VK_TRUE : VK_FALSE;
        features2.features.shaderInt64 =
            physicalFeatures.shaderInt64 == VK_TRUE ? VK_TRUE : VK_FALSE;
        // BC圧縮テクスチャは、対応しているデバイスだけで有効にする。
        features2.features.textureCompressionBC =
            physicalFeatures.textureCompressionBC == VK_TRUE ? VK_TRUE : VK_FALSE;
        // VT の要求（フィードバック）は材質のフラグメントシェーダーが storage buffer へ書く。対応しているデバイスだけで有効にする。
        features2.features.fragmentStoresAndAtomics =
            physicalFeatures.fragmentStoresAndAtomics == VK_TRUE ? VK_TRUE : VK_FALSE;
        // フラグメントシェーダーの gl_PrimitiveID（SPIR-V の Geometry 機能）は geometryShader の有効化が前提。
        // ジオメトリシェーダー自体は使わない。対応しているデバイスだけで有効にする。
        features2.features.geometryShader =
            physicalFeatures.geometryShader == VK_TRUE ? VK_TRUE : VK_FALSE;
        // RG16F などを形式を明示した storage image として扱うために要る。対応しているデバイスだけで有効にする。
        features2.features.shaderStorageImageExtendedFormats =
            physicalFeatures.shaderStorageImageExtendedFormats == VK_TRUE ? VK_TRUE : VK_FALSE;
        // 点光源のキューブシャドウはキューブ配列（samplerCubeArray）で読む。
        features2.features.imageCubeArray =
            physicalFeatures.imageCubeArray == VK_TRUE ? VK_TRUE : VK_FALSE;
        // Vulkan 1.2 機能: 対応している場合のみ drawIndirectCount などを有効化する（照会は sparse の判定でも使う）
        vk::PhysicalDeviceVulkan12Features vulkan12Query{};
        vk::PhysicalDeviceFeatures2 features2Query{};
        features2Query.pNext = &vulkan12Query;
        m_physicalDevice.getFeatures2(&features2Query);

        // sparse（部分常駐）テクスチャ。結び付け用のキューの族が見つかり、対応しているときだけ有効にする。
        // 部分常駐の各機能は sparseBinding が前提。結び付けの順序付けにタイムラインセマフォ（Vulkan 1.2）も要る。
        const bool bSparseTimelineSupported = m_deviceProperties.apiVersion >= VK_API_VERSION_1_2 &&
                                              vulkan12Query.timelineSemaphore == VK_TRUE;
        const bool bSparseTimelineEnabled = m_sparseQueueFamilyIndex != UINT32_MAX &&
                                            physicalFeatures.sparseBinding == VK_TRUE && bSparseTimelineSupported;
        if (bSparseTimelineEnabled)
        {
            features2.features.sparseBinding = VK_TRUE;
            features2.features.sparseResidencyImage2D =
                physicalFeatures.sparseResidencyImage2D == VK_TRUE ? VK_TRUE : VK_FALSE;
            features2.features.sparseResidencyAliased =
                physicalFeatures.sparseResidencyAliased == VK_TRUE ? VK_TRUE : VK_FALSE;
            features2.features.shaderResourceResidency =
                physicalFeatures.shaderResourceResidency == VK_TRUE ? VK_TRUE : VK_FALSE;
            features2.features.shaderResourceMinLod =
                physicalFeatures.shaderResourceMinLod == VK_TRUE ? VK_TRUE : VK_FALSE;
        }
        m_enabledDeviceFeatures = features2.features;

        m_vulkan12Features = vk::PhysicalDeviceVulkan12Features{};
        // sparse の結び付けの順序付けにタイムラインセマフォを使うので、有効にできたときだけ載せる
        m_vulkan12Features.timelineSemaphore = bSparseTimelineEnabled ? VK_TRUE : VK_FALSE;
        m_vulkan12Features.drawIndirectCount =
            vulkan12Query.drawIndirectCount == VK_TRUE ? VK_TRUE : VK_FALSE;
        m_vulkan12Features.bufferDeviceAddress =
            vulkan12Query.bufferDeviceAddress == VK_TRUE ? VK_TRUE : VK_FALSE;
        // 配列sampled imageの非一様添字は、PTの材質texture配列が対応時だけ使う。
        m_vulkan12Features.shaderSampledImageArrayNonUniformIndexing =
            vulkan12Query.shaderSampledImageArrayNonUniformIndexing == VK_TRUE ? VK_TRUE : VK_FALSE;
        // 光線の経路から材質のテクスチャを引く配列に使う。
        m_vulkan12Features.descriptorBindingSampledImageUpdateAfterBind =
            vulkan12Query.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE ? VK_TRUE : VK_FALSE;
        m_vulkan12Features.descriptorBindingPartiallyBound =
            vulkan12Query.descriptorBindingPartiallyBound == VK_TRUE ? VK_TRUE : VK_FALSE;
        // storage buffer・shared memory の 64bit アトミック（ソフトウェアラスタの深度+IDの詰め込み用）。
        // SPIR-V の Int64Atomics は Int64 が前提なので、shaderInt64 を有効にできるときだけ載せる。
        const bool bInt64Enabled = features2.features.shaderInt64 == VK_TRUE;
        m_vulkan12Features.shaderBufferInt64Atomics =
            bInt64Enabled && vulkan12Query.shaderBufferInt64Atomics == VK_TRUE ? VK_TRUE : VK_FALSE;
        m_vulkan12Features.shaderSharedInt64Atomics =
            bInt64Enabled && vulkan12Query.shaderSharedInt64Atomics == VK_TRUE ? VK_TRUE : VK_FALSE;
        features2.pNext = &m_vulkan12Features;

        // 選んだ GPU の照会結果に上書きを適用し、論理デバイスの作成と能力の報告で共有する。
        const auto availableDeviceExtensions = EnumerateDeviceExtensionNames(m_physicalDevice);
        OptionalFeatureAvailability rawAvailability;
        rawAvailability.RayTracing = QueryRayTracingAvailability(
            m_physicalDevice, m_deviceProperties.apiVersion, availableDeviceExtensions,
            m_vulkan12Features.bufferDeviceAddress == VK_TRUE);
        rawAvailability.bCooperativeVectorExtension =
            availableDeviceExtensions.contains(String(VK_NV_COOPERATIVE_VECTOR_EXTENSION_NAME));
        rawAvailability.bClusterAccelerationStructureExtension =
            availableDeviceExtensions.contains(String("VK_NV_cluster_acceleration_structure"));
        m_optionalFeatureAvailability = ApplyCapabilityOverrides(rawAvailability, m_capabilityOverrides);

        auto extensions = GetDeviceExtensions();
        const RayTracingCapabilities rayTracingCapabilities =
            ResolveRayTracingCapabilities(m_optionalFeatureAvailability.RayTracing);
        m_accelerationStructureFeatures = vk::PhysicalDeviceAccelerationStructureFeaturesKHR{};
        m_accelerationStructureFeatures.accelerationStructure =
            rayTracingCapabilities.bAccelerationStructure ? VK_TRUE : VK_FALSE;
        m_rayQueryFeatures = vk::PhysicalDeviceRayQueryFeaturesKHR{};
        m_rayQueryFeatures.rayQuery = rayTracingCapabilities.bRayQuery ? VK_TRUE : VK_FALSE;
        m_rayTracingPipelineFeatures = vk::PhysicalDeviceRayTracingPipelineFeaturesKHR{};
        m_rayTracingPipelineFeatures.rayTracingPipeline =
            rayTracingCapabilities.bRayTracingPipeline ? VK_TRUE : VK_FALSE;

        if (rayTracingCapabilities.bAccelerationStructure)
        {
            extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
            extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        }
        if (rayTracingCapabilities.bRayQuery)
        {
            extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        }
        if (rayTracingCapabilities.bRayTracingPipeline)
        {
            extensions.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
        }

        bool bDeviceFaultRequested = false;
        bool bCooperativeVectorRequested = false;
#if defined(VK_EXT_device_address_binding_report)
        bool bAddressBindingReportRequested = false;
#endif
        for (const auto *ext : extensions)
        {
            if (String(ext) == String(VK_EXT_DEVICE_FAULT_EXTENSION_NAME))
            {
                bDeviceFaultRequested = true;
            }

            if (String(ext) == String(VK_NV_COOPERATIVE_VECTOR_EXTENSION_NAME))
            {
                bCooperativeVectorRequested = true;
            }

#if defined(VK_EXT_device_address_binding_report)
            if (String(ext) == String(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME))
            {
                bAddressBindingReportRequested = true;
            }
#endif
        }

        if (bDeviceFaultRequested)
        {
            VkPhysicalDeviceFaultFeaturesEXT deviceFaultFeaturesQuery{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT,
                nullptr,
                VK_FALSE,
                VK_FALSE};
            vk::PhysicalDeviceFeatures2 deviceFaultFeatures2Query{};
            deviceFaultFeatures2Query.pNext = &deviceFaultFeaturesQuery;
            m_physicalDevice.getFeatures2(&deviceFaultFeatures2Query);

            m_deviceFaultFeatures.deviceFault =
                deviceFaultFeaturesQuery.deviceFault == VK_TRUE ? VK_TRUE : VK_FALSE;
            m_deviceFaultFeatures.deviceFaultVendorBinary =
                m_deviceFaultFeatures.deviceFault == VK_TRUE &&
                deviceFaultFeaturesQuery.deviceFaultVendorBinary == VK_TRUE ? VK_TRUE : VK_FALSE;
        }

#if defined(VK_EXT_device_address_binding_report)
        m_addressBindingReportFeatures = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT,
            nullptr,
            VK_FALSE};
        if (bAddressBindingReportRequested)
        {
            VkPhysicalDeviceAddressBindingReportFeaturesEXT addressBindingReportFeaturesQuery{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT,
                nullptr,
                VK_FALSE};
            vk::PhysicalDeviceFeatures2 addressBindingReportFeatures2Query{};
            addressBindingReportFeatures2Query.pNext = &addressBindingReportFeaturesQuery;
            m_physicalDevice.getFeatures2(&addressBindingReportFeatures2Query);

            m_addressBindingReportFeatures.reportAddressBinding =
                addressBindingReportFeaturesQuery.reportAddressBinding == VK_TRUE ? VK_TRUE : VK_FALSE;
        }
#endif

        void **featuresTail = &m_vulkan12Features.pNext;
        if (m_deviceFaultFeatures.deviceFault == VK_TRUE)
        {
            *featuresTail = &m_deviceFaultFeatures;
            featuresTail = &m_deviceFaultFeatures.pNext;
        }

        if (bCooperativeVectorRequested)
        {
            m_cooperativeVectorFeatures = vk::PhysicalDeviceCooperativeVectorFeaturesNV{};
            m_cooperativeVectorFeatures.cooperativeVector = VK_TRUE;
            m_cooperativeVectorFeatures.cooperativeVectorTraining = VK_FALSE;

            *featuresTail = &m_cooperativeVectorFeatures;
            featuresTail = &m_cooperativeVectorFeatures.pNext;
        }

        if (rayTracingCapabilities.bAccelerationStructure)
        {
            *featuresTail = &m_accelerationStructureFeatures;
            featuresTail = &m_accelerationStructureFeatures.pNext;
        }

        if (rayTracingCapabilities.bRayQuery)
        {
            *featuresTail = &m_rayQueryFeatures;
            featuresTail = &m_rayQueryFeatures.pNext;
        }

        if (rayTracingCapabilities.bRayTracingPipeline)
        {
            *featuresTail = &m_rayTracingPipelineFeatures;
            featuresTail = &m_rayTracingPipelineFeatures.pNext;
        }

#if defined(VK_EXT_device_address_binding_report)
        if (m_addressBindingReportFeatures.reportAddressBinding == VK_TRUE)
        {
            *featuresTail = &m_addressBindingReportFeatures;
            featuresTail = &m_addressBindingReportFeatures.pNext;
        }
#endif
        *featuresTail = nullptr;

        // デバイス作成情報
        vk::DeviceCreateInfo createInfo{};
        createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
        createInfo.pQueueCreateInfos = queueCreateInfos.data();
        createInfo.pEnabledFeatures = nullptr; // Features2使用時はnullptr
        createInfo.pNext = &features2;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        createInfo.ppEnabledExtensionNames = extensions.data();

        // バリデーションレイヤー
        if (m_bValidationEnabled)
        {
            createInfo.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
            createInfo.ppEnabledLayerNames = validationLayers.data();
        }
        else
        {
            createInfo.enabledLayerCount = 0;
        }

        // デバイス作成
        auto result = m_physicalDevice.createDevice(createInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("Vulkan論理デバイスの作成に失敗しました");
        }
        m_device = result.value;

        // デバイスレベルの関数ポインタを初期化
        VULKAN_HPP_DEFAULT_DISPATCHER.init(m_device);

        // キューハンドルを取得
        m_graphicsQueue = m_device.getQueue(m_graphicsQueueFamilyIndex, 0);
        m_presentQueue = m_device.getQueue(m_presentQueueFamilyIndex, 0);
        m_computeQueue = m_device.getQueue(m_computeQueueFamilyIndex, 0);

        if (m_transferQueueFamilyIndex != UINT32_MAX)
        {
            m_transferQueue = m_device.getQueue(m_transferQueueFamilyIndex, 0);
        }
        else
        {
            m_transferQueue = m_graphicsQueue;
        }

        if (m_enabledDeviceFeatures.sparseBinding == VK_TRUE)
        {
            m_sparseBindingQueue = m_device.getQueue(m_sparseQueueFamilyIndex, 0);

            // 結び付けの順序付けに使うタイムラインセマフォ（結び付け同士・結び付けからグラフィックスの提出へ）。
            // 結び付けごとに値を1つ進めて通知するので、待つ側の完了を待たずに次の通知を出してよい。
            vk::SemaphoreTypeCreateInfo timelineInfo{};
            timelineInfo.semaphoreType = vk::SemaphoreType::eTimeline;
            timelineInfo.initialValue = 0;
            vk::SemaphoreCreateInfo semaphoreInfo{};
            semaphoreInfo.pNext = &timelineInfo;
            const auto timelineResult = m_device.createSemaphore(semaphoreInfo);
            if (timelineResult.result == vk::Result::eSuccess)
            {
                m_sparseBindTimeline = timelineResult.value;
            }
            else
            {
                NORVES_LOG_ERROR("Vulkan", "sparseの結び付け用セマフォを作成できません: result=%d",
                                 static_cast<int>(timelineResult.result));
            }

            // 描画の完了を通知するタイムラインセマフォ。タイルを外す結び付けが、それまでに提出した描画の完了を待つ。
            const auto renderTimelineResult = m_device.createSemaphore(semaphoreInfo);
            if (renderTimelineResult.result == vk::Result::eSuccess)
            {
                m_renderTimeline = renderTimelineResult.value;
            }
            else
            {
                NORVES_LOG_ERROR("Vulkan", "描画の完了通知用セマフォを作成できません: result=%d",
                                 static_cast<int>(renderTimelineResult.result));
            }
        }
    }

    // コマンドプールの作成（呼び出し側が所有し、破棄する）
    vk::CommandPool VulkanDevice::CreateExclusiveCommandPool()
    {
        vk::CommandPoolCreateInfo poolInfo{};
        poolInfo.queueFamilyIndex = m_graphicsQueueFamilyIndex;
        poolInfo.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;

        auto result = m_device.createCommandPool(poolInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("コマンドプールの作成に失敗しました");
        }
        return result.value;
    }

    // 呼んだスレッド用の単発コマンドのプール。スレッドごとに初回に作り、デバイスの破棄まで持つ。
    vk::CommandPool VulkanDevice::GetSingleTimeCommandPool()
    {
        const Thread::Thread::ThreadId self = Thread::Thread::GetCurrentThreadId();

        Thread::ScopedLock lock(m_singleTimePoolMutex);
        for (const SingleTimePoolEntry &entry : m_singleTimePools)
        {
            if (entry.Owner == self)
            {
                return entry.Pool;
            }
        }

        const vk::CommandPool pool = CreateExclusiveCommandPool();
        m_singleTimePools.push_back({self, pool});
        return pool;
    }

    // フォーマット変換マップの初期化
    void VulkanDevice::InitFormatMaps()
    {
        for (const VulkanFormatMapping &mapping : kVulkanFormatTable)
        {
            m_formatMap[mapping.RhiFormat] = mapping.VkFormat;
            m_reverseFormatMap[mapping.VkFormat] = mapping.RhiFormat;
        }
    }

    // バリデーションレイヤーのサポート確認
    bool VulkanDevice::CheckValidationLayerSupport()
    {
        // レイヤー一覧の取得
        auto layersResult = vk::enumerateInstanceLayerProperties();
        if (layersResult.result != vk::Result::eSuccess)
        {
            return false;
        }

        auto availableLayers = layersResult.value;

        // 必要なレイヤーが全て存在するか確認
        for (const char *layerName : validationLayers)
        {
            bool bLayerFound = false;

            for (const auto &layerProperties : availableLayers)
            {
                if (strcmp(layerName, layerProperties.layerName) == 0)
                {
                    bLayerFound = true;
                    break;
                }
            }

            if (!bLayerFound)
            {
                return false;
            }
        }

        return true;
    }

    // 物理デバイスから選定の候補を作る（選定の関数は Vulkan の型を見ないので、ここで必要な値を全部埋める）
    RHI::PhysicalDeviceCandidate VulkanDevice::DescribePhysicalDeviceCandidate(vk::PhysicalDevice device,
                                                                              const VulkanQueueFamilyIndices &queues)
    {
        const vk::PhysicalDeviceProperties deviceProperties = device.getProperties();
        const vk::PhysicalDeviceFeatures deviceFeatures = device.getFeatures();
        const vk::PhysicalDeviceMemoryProperties memoryProperties = device.getMemoryProperties();

        RHI::PhysicalDeviceCandidate candidate;
        candidate.Name = String(deviceProperties.deviceName.data());
        candidate.Kind = ToPhysicalDeviceKind(deviceProperties.deviceType);
        candidate.DeviceLocalHeapBytes = SumDeviceLocalHeapBytes(memoryProperties);
        candidate.ApiVersion = deviceProperties.apiVersion;
        candidate.VendorId = deviceProperties.vendorID;
        candidate.DriverVersion = deviceProperties.driverVersion;
        candidate.bHasRequiredQueues = queues.Graphics != UINT32_MAX && queues.Compute != UINT32_MAX;
        candidate.bSamplerAnisotropy = deviceFeatures.samplerAnisotropy == VK_TRUE;

        const auto availableExtensions = EnumerateDeviceExtensionNames(device);
        candidate.bHasSwapchain = true;
        for (const auto &ext : baseDeviceExtensions)
        {
            if (!availableExtensions.contains(String(ext)))
            {
                candidate.bHasSwapchain = false;
                break;
            }
        }

        bool bBufferDeviceAddress = false;
        if (candidate.ApiVersion >= VK_API_VERSION_1_2)
        {
            vk::PhysicalDeviceVulkan12Features vulkan12Features{};
            vk::PhysicalDeviceFeatures2 features2{};
            features2.pNext = &vulkan12Features;
            device.getFeatures2(&features2);
            bBufferDeviceAddress = vulkan12Features.bufferDeviceAddress == VK_TRUE;
        }
        const RayTracingCapabilities caps = ResolveRayTracingCapabilities(
            QueryRayTracingAvailability(device, candidate.ApiVersion, availableExtensions, bBufferDeviceAddress));
        candidate.bRayTracing = caps.bRayQuery || caps.bRayTracingPipeline;

        return candidate;
    }

    // 必要なインスタンス拡張機能を取得
    VariableArray<const char *> VulkanDevice::GetRequiredExtensions()
    {
        VariableArray<const char *> extensions;

        // ウィンドウシステム連携のための拡張機能
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);

        // プラットフォーム固有の拡張機能
#ifdef _WIN32
        extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#elif defined(__linux__)
        extensions.push_back(VK_KHR_XCB_SURFACE_EXTENSION_NAME);
#endif

        // バリデーション関連の拡張機能
        if (m_bValidationEnabled)
        {
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }

        if (HasOptionalExtension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
        {
            extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
            NORVES_LOG_INFO("VulkanDevice", "任意拡張を有効化: VK_EXT_swapchain_colorspace");
        }

        return extensions;
    }

    // 必要なデバイス拡張機能を取得
    VariableArray<const char *> VulkanDevice::GetDeviceExtensions()
    {
        VariableArray<const char *> extensions = baseDeviceExtensions;

        if (!m_physicalDevice)
        {
            return extensions;
        }

        const auto available = EnumerateDeviceExtensionNames(m_physicalDevice);
        const auto hasExtension = [&available](const char* name)
        {
            return available.contains(String(name));
        };

        // VK_NV_cooperative_vector（Neural Shaders）
        if (m_optionalFeatureAvailability.bCooperativeVectorExtension)
        {
            extensions.push_back(VK_NV_COOPERATIVE_VECTOR_EXTENSION_NAME);
            NORVES_LOG_INFO("VulkanDevice", "Optional extension enabled: VK_NV_cooperative_vector");
        }

        if (hasExtension(VK_EXT_DEVICE_FAULT_EXTENSION_NAME))
        {
            extensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
            NORVES_LOG_INFO("VulkanDevice", "Optional extension enabled: VK_EXT_device_fault");
        }

#if defined(VK_EXT_device_address_binding_report)
        if (m_bValidationEnabled && hasExtension(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME))
        {
            extensions.push_back(VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME);
            NORVES_LOG_INFO("VulkanDevice", "Optional extension enabled: VK_EXT_device_address_binding_report");
        }
#endif

        // VK_EXT_memory_budget（DeviceLocal ヒープの予算と使用量の取得。無くても動作する）
        m_bMemoryBudgetExtensionEnabled = false;
        if (hasExtension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
        {
            extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            m_bMemoryBudgetExtensionEnabled = true;
            NORVES_LOG_INFO("VulkanDevice", "任意拡張を有効化: VK_EXT_memory_budget");
        }

        m_bDiagnosticCheckpointsEnabled = false;
        if (hasExtension(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME))
        {
            extensions.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
            m_bDiagnosticCheckpointsEnabled = true;
            NORVES_LOG_INFO("VulkanDevice", "任意拡張を有効化: VK_NV_device_diagnostic_checkpoints");
        }

        if (hasExtension(VK_EXT_HDR_METADATA_EXTENSION_NAME))
        {
            extensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
            NORVES_LOG_INFO("VulkanDevice", "任意拡張を有効化: VK_EXT_hdr_metadata");
        }

        return extensions;
    }

    // DeviceLocal ヒープの予算と使用量（拡張が無効なら bValid=false）
    VideoMemoryBudget VulkanDevice::GetVideoMemoryBudget() const
    {
        VideoMemoryBudget result;
        if (!m_physicalDevice)
        {
            return result;
        }

        // ヒープの大きさは拡張の有無に依らず取れるので、拡張が無いときもここで埋めて返す
        if (!m_bMemoryBudgetExtensionEnabled)
        {
            const vk::PhysicalDeviceMemoryProperties memoryProperties = m_physicalDevice.getMemoryProperties();
            for (uint32_t i = 0; i < memoryProperties.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i)
            {
                if (memoryProperties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)
                {
                    result.DeviceLocalHeapBytes += memoryProperties.memoryHeaps[i].size;
                }
            }
            return ApplyVideoMemoryBudgetOverride(result, m_capabilityOverrides);
        }

        vk::PhysicalDeviceMemoryBudgetPropertiesEXT budgetProperties{};
        vk::PhysicalDeviceMemoryProperties2 memoryProperties2{};
        memoryProperties2.pNext = &budgetProperties;
        m_physicalDevice.getMemoryProperties2(&memoryProperties2);

        const uint32_t heapCount = memoryProperties2.memoryProperties.memoryHeapCount;
        for (uint32_t i = 0; i < heapCount && i < VK_MAX_MEMORY_HEAPS; ++i)
        {
            if (memoryProperties2.memoryProperties.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)
            {
                result.BudgetBytes += budgetProperties.heapBudget[i];
                result.UsageBytes += budgetProperties.heapUsage[i];
                result.DeviceLocalHeapBytes += memoryProperties2.memoryProperties.memoryHeaps[i].size;
            }
        }

        // 拡張が有効なら取得は成功とし、予算が 0 の場合も呼び出し側へ伝える。
        result.bValid = true;
        return ApplyVideoMemoryBudgetOverride(result, m_capabilityOverrides);
    }

    // キューファミリーのインデックス取得（結果は候補ごとに返し、メンバに書かない）
    VulkanQueueFamilyIndices VulkanDevice::FindQueueFamilies(vk::PhysicalDevice device)
    {
        VulkanQueueFamilyIndices indices;

        // キューファミリーのプロパティ取得
        auto queueFamilies = device.getQueueFamilyProperties();

        // グラフィックスキューファミリーを探す
        for (uint32_t i = 0; i < queueFamilies.size(); i++)
        {
            const auto &queueFamily = queueFamilies[i];

            // グラフィックスキュー
            if (queueFamily.queueFlags & vk::QueueFlagBits::eGraphics)
            {
                indices.Graphics = i;
                indices.Present = i; // 通常はグラフィックスキューでプレゼントも可能
            }

            // コンピュートキュー（可能ならグラフィックスとは別のキューを使用）
            if (queueFamily.queueFlags & vk::QueueFlagBits::eCompute)
            {
                if (indices.Compute == UINT32_MAX ||
                    !(queueFamily.queueFlags & vk::QueueFlagBits::eGraphics))
                {
                    indices.Compute = i;
                }
            }

            // 転送専用キュー（可能ならグラフィックスとは別のキューを使用）
            if (queueFamily.queueFlags & vk::QueueFlagBits::eTransfer)
            {
                if (indices.Transfer == UINT32_MAX ||
                    !(queueFamily.queueFlags & vk::QueueFlagBits::eGraphics))
                {
                    indices.Transfer = i;
                }
            }
        }

        // sparse の結び付けキュー: グラフィックスの族が持てばそれを使い、無ければ持つ最初の族
        if (indices.Graphics != UINT32_MAX &&
            (queueFamilies[indices.Graphics].queueFlags & vk::QueueFlagBits::eSparseBinding))
        {
            indices.Sparse = indices.Graphics;
        }
        else
        {
            for (uint32_t i = 0; i < queueFamilies.size(); i++)
            {
                if (queueFamilies[i].queueFlags & vk::QueueFlagBits::eSparseBinding)
                {
                    indices.Sparse = i;
                    break;
                }
            }
        }

        return indices;
    }

    // メモリタイプのインデックス検索
    uint32_t VulkanDevice::FindMemoryType(uint32_t typeFilter, vk::MemoryPropertyFlags properties,
                                          vk::MemoryPropertyFlags excluded) const
    {
        for (uint32_t i = 0; i < m_memoryProperties.memoryTypeCount; i++)
        {
            const vk::MemoryPropertyFlags flags = m_memoryProperties.memoryTypes[i].propertyFlags;
            if ((typeFilter & (1 << i)) && (flags & properties) == properties && !(flags & excluded))
            {
                return i;
            }
        }

        throw std::runtime_error("適切なメモリタイプが見つかりません");
    }

    // 単発コマンドバッファ開始
    vk::CommandBuffer VulkanDevice::BeginSingleTimeCommands()
    {
        vk::CommandBufferAllocateInfo allocInfo{};
        allocInfo.level = vk::CommandBufferLevel::ePrimary;
        allocInfo.commandPool = GetSingleTimeCommandPool();
        allocInfo.commandBufferCount = 1;

        auto allocResult = m_device.allocateCommandBuffers(allocInfo);
        if (allocResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("単発コマンドバッファの割り当てに失敗しました");
        }

        vk::CommandBuffer commandBuffer = allocResult.value[0];

        vk::CommandBufferBeginInfo beginInfo{};
        beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;

        auto beginResult = commandBuffer.begin(beginInfo);
        if (beginResult != vk::Result::eSuccess)
        {
            throw std::runtime_error("コマンドバッファの開始に失敗しました");
        }

        return commandBuffer;
    }

    // 単発コマンドバッファ終了
    void VulkanDevice::EndSingleTimeCommands(vk::CommandBuffer commandBuffer)
    {
#if NORVES_ENABLE_STATS
        // 呼び出し元を集計で名前にするため、この関数を呼んだ所からのスタックを取る
        void *callerFrames[kImmediateSubmitStackFrames] = {};
        const uint32_t callerFrameCount = CaptureStackBackTrace(1, kImmediateSubmitStackFrames, callerFrames, nullptr);
#endif
        // Begin と同じスレッドで呼ぶので、確保したプールと同じものが返る
        const vk::CommandPool commandPool = GetSingleTimeCommandPool();
        uint32_t failurePoint = 0;
        if (g_testFailureDevice == this)
        {
            failurePoint = static_cast<uint32_t>(g_testFailurePoint);
            g_testFailureDevice = nullptr;
            g_testFailurePoint = SingleTimeCommandFailurePointForTesting::None;
            g_lastTestFailureDevice = this;
            ++g_testFailureHitCount;
        }

        const bool bIsTextureUpdate = g_textureUpdateSyncScopeDevice == m_device;
        const bool bHasTextureUpdateStagingResources =
            g_registeredTextureUpdateStagingDevice == m_device &&
            g_registeredTextureUpdateStagingBuffer &&
            g_registeredTextureUpdateStagingMemory;
        if (g_registeredTextureUpdateStagingDevice == m_device)
        {
            g_registeredTextureUpdateStagingDevice = nullptr;
            g_registeredTextureUpdateStagingBuffer = nullptr;
            g_registeredTextureUpdateStagingMemory = nullptr;
        }

        const vk::Result endResult = failurePoint ==
                static_cast<uint32_t>(SingleTimeCommandFailurePointForTesting::End)
            ? vk::Result::eErrorUnknown
            : commandBuffer.end();
        if (endResult != vk::Result::eSuccess)
        {
            if (bIsTextureUpdate)
            {
                g_textureUpdateLayoutRollbackRequested = true;
            }
            m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
            throw std::runtime_error("単発コマンドバッファの終了に失敗しました");
        }

        try
        {
            ReserveDeferredCommandBufferSlot();
        }
        catch (...)
        {
            if (bIsTextureUpdate)
            {
                g_textureUpdateLayoutRollbackRequested = true;
            }
            m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
            throw;
        }

        vk::SubmitInfo submitInfo{};
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &commandBuffer;

        // 描画の完了を通知する値の割り当てと提出を、結び付けの提出と同じミューテックスの下で行う
        // （失敗したときは窓口の破棄で値が戻る）。
#if NORVES_ENABLE_STATS
        const auto submitLockStart = std::chrono::steady_clock::now();
#endif
        GraphicsSubmitScope submitScope(*this);
#if NORVES_ENABLE_STATS
        const double submitLockWaitMs = ElapsedImmediateSubmitMs(submitLockStart);
#endif
        vk::Semaphore renderSignalSemaphore;
        uint64_t renderSignalValue = 0;
        vk::TimelineSemaphoreSubmitInfo renderTimelineInfo{};
        if (submitScope.AcquireRenderSignal(renderSignalSemaphore, renderSignalValue))
        {
            renderTimelineInfo.signalSemaphoreValueCount = 1;
            renderTimelineInfo.pSignalSemaphoreValues = &renderSignalValue;
            submitInfo.pNext = &renderTimelineInfo;
            submitInfo.signalSemaphoreCount = 1;
            submitInfo.pSignalSemaphores = &renderSignalSemaphore;
        }

        const vk::Result submitResult = failurePoint ==
                static_cast<uint32_t>(SingleTimeCommandFailurePointForTesting::Submit)
            ? vk::Result::eErrorUnknown
            : m_graphicsQueue.submit(1, &submitInfo, nullptr);
        if (submitResult == vk::Result::eSuccess)
        {
            submitScope.Commit();
        }
        if (submitResult != vk::Result::eSuccess)
        {
            CancelDeferredCommandBufferSlot();
            if (bIsTextureUpdate && submitResult != vk::Result::eErrorDeviceLost)
            {
                g_textureUpdateLayoutRollbackRequested = true;
            }
            m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
            ThrowIfFatalResult(submitResult, "キューへの送信に失敗しました");
            throw std::runtime_error("キューへの送信に失敗しました");
        }

        const bool bInjectWaitFailure =
            failurePoint == static_cast<uint32_t>(SingleTimeCommandFailurePointForTesting::Wait) ||
            failurePoint == static_cast<uint32_t>(SingleTimeCommandFailurePointForTesting::WaitAndFallback);
        g_queueWaitIdleCallCount.fetch_add(1, std::memory_order_relaxed);
        // 提出の窓口は Commit で手放してあるので、待機は改めてキューのミューテックスを取る
        // （描画スレッドの提出・プレゼントと同じキューを同時に触らない）
        vk::Result queueWaitResult = vk::Result::eSuccess;
#if NORVES_ENABLE_STATS
        double queueLockWaitMs = 0.0;
        double gpuWaitMs = 0.0;
#endif
        {
            // 呼んだスレッドの区間。キューのロックの待ちと GPU の完了の待ちを分けて集計する
            NORVES_PROFILE_SCOPE("RHI.ImmediateSubmitWait");
#if NORVES_ENABLE_STATS
            const auto queueLockStart = std::chrono::steady_clock::now();
#endif
            Thread::ScopedLock queueLock(m_sparseBindMutex);
#if NORVES_ENABLE_STATS
            queueLockWaitMs = ElapsedImmediateSubmitMs(queueLockStart);
            const auto gpuWaitStart = std::chrono::steady_clock::now();
#endif
            queueWaitResult = bInjectWaitFailure
                ? vk::Result::eErrorOutOfHostMemory
                : static_cast<vk::Result>(
                      VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueWaitIdle(static_cast<VkQueue>(m_graphicsQueue)));
#if NORVES_ENABLE_STATS
            gpuWaitMs = ElapsedImmediateSubmitMs(gpuWaitStart);
#endif
        }
#if NORVES_ENABLE_STATS
        // 名前の解決（初回はシンボルの読み込み）はキューのロックの外で行う。
        // 集計の失敗（確保の失敗）で後ろのコマンドバッファの後始末を飛ばさない
        try
        {
            RecordImmediateSubmit(callerFrames, callerFrameCount, submitLockWaitMs + queueLockWaitMs, gpuWaitMs);
        }
        catch (...)
        {
        }
#endif
#if NORVES_BUILD_DEVELOPMENT
        // 実際の待機が完了してから注入し、コマンドバッファを解放できるようにする。
        if (queueWaitResult == vk::Result::eSuccess && ConsumeForcedDeviceLost(ForcedDeviceLostPoint::Submit))
        {
            CancelDeferredCommandBufferSlot();
            m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
            ThrowForcedDeviceLost("キューの完了待機に失敗しました（注入）");
        }
#endif
        if (queueWaitResult != vk::Result::eSuccess)
        {
            if (queueWaitResult == vk::Result::eErrorDeviceLost)
            {
                CancelDeferredCommandBufferSlot();
                m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
                ThrowIfFatalResult(queueWaitResult, "キューの完了待機に失敗しました");
            }

            const VkResult deviceWaitResult =
                failurePoint == static_cast<uint32_t>(SingleTimeCommandFailurePointForTesting::WaitAndFallback)
                    ? VK_ERROR_OUT_OF_HOST_MEMORY
                    : WaitIdleWithoutResultCheck(m_device, "EndSingleTimeCommands fallback");
            if (deviceWaitResult == VK_SUCCESS || deviceWaitResult == VK_ERROR_DEVICE_LOST)
            {
                CancelDeferredCommandBufferSlot();
                m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
                if (deviceWaitResult == VK_ERROR_DEVICE_LOST)
                {
                    ThrowIfFatalResult(static_cast<vk::Result>(deviceWaitResult), "キューの完了待機に失敗しました");
                }
            }
            else
            {
                DeferSingleTimeCommandBuffer(m_device, commandPool, commandBuffer);
                if (bIsTextureUpdate && bHasTextureUpdateStagingResources)
                {
                    g_textureUpdateStagingDeferralRequested = true;
                }
            }
            ThrowIfFatalResult(queueWaitResult, "キューの完了待機に失敗しました");
            throw std::runtime_error("キューの完了待機に失敗しました");
        }

        CancelDeferredCommandBufferSlot();
        m_device.freeCommandBuffers(commandPool, 1, &commandBuffer);
    }

    // サポートするフォーマットを検索
    vk::Format VulkanDevice::FindSupportedFormat(
        const VariableArray<vk::Format> &candidates,
        vk::ImageTiling tiling,
        vk::FormatFeatureFlags features) const
    {
        for (vk::Format format : candidates)
        {
            auto props = m_physicalDevice.getFormatProperties(format);

            if (tiling == vk::ImageTiling::eLinear && (props.linearTilingFeatures & features) == features)
            {
                return format;
            }
            else if (tiling == vk::ImageTiling::eOptimal && (props.optimalTilingFeatures & features) == features)
            {
                return format;
            }
        }

        throw std::runtime_error("サポートされているフォーマットが見つかりません");
    }

    bool VulkanDevice::IsFormatSupported(Format format, FormatUsage usage) const
    {
        const vk::Format vkFormat = ToVkFormat(format);
        if (vkFormat == vk::Format::eUndefined)
        {
            return false;
        }

        vk::FormatFeatureFlags requiredFeatures;
        switch (usage)
        {
        case FormatUsage::Sampled:
            requiredFeatures = vk::FormatFeatureFlagBits::eSampledImage;
            break;
        case FormatUsage::RenderTarget:
            requiredFeatures = GetFormatInfo(format).bDepth
                ? vk::FormatFeatureFlagBits::eDepthStencilAttachment
                : vk::FormatFeatureFlagBits::eColorAttachment;
            break;
        case FormatUsage::Storage:
            requiredFeatures = vk::FormatFeatureFlagBits::eStorageImage;
            break;
        case FormatUsage::LinearMipGeneration:
            if (IsBlockCompressedFormat(format))
            {
                return false;
            }
            requiredFeatures = vk::FormatFeatureFlagBits::eBlitSrc |
                               vk::FormatFeatureFlagBits::eBlitDst |
                               vk::FormatFeatureFlagBits::eSampledImageFilterLinear;
            break;
        default:
            return false;
        }

        const vk::FormatFeatureFlags features =
            GetVkPhysicalDevice().getFormatProperties(vkFormat).optimalTilingFeatures;
        return (features & requiredFeatures) == requiredFeatures;
    }

    // RHI Format → vk::Format変換
    vk::Format VulkanDevice::ToVkFormat(Format format) const
    {
        auto it = m_formatMap.find(format);
        if (it != m_formatMap.end())
        {
            return it->second;
        }
        return vk::Format::eUndefined;
    }

    // vk::Format → RHI Format変換
    Format VulkanDevice::FromVkFormat(vk::Format format) const
    {
        auto it = m_reverseFormatMap.find(format);
        if (it != m_reverseFormatMap.end())
        {
            return it->second;
        }
        return Format::UNKNOWN;
    }

#if defined(VK_EXT_device_address_binding_report)
    namespace
    {
        const char *GetAddressBindingTypeName(VkDeviceAddressBindingTypeEXT bindingType)
        {
            switch (bindingType)
            {
            case VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT:
                return "bind";
            case VK_DEVICE_ADDRESS_BINDING_TYPE_UNBIND_EXT:
                return "unbind";
            default:
                return "unknown";
            }
        }

        const char *GetDebugObjectTypeName(VkObjectType objectType)
        {
            switch (objectType)
            {
            case VK_OBJECT_TYPE_BUFFER:
                return "VK_OBJECT_TYPE_BUFFER";
            case VK_OBJECT_TYPE_IMAGE:
                return "VK_OBJECT_TYPE_IMAGE";
            case VK_OBJECT_TYPE_DEVICE_MEMORY:
                return "VK_OBJECT_TYPE_DEVICE_MEMORY";
            case VK_OBJECT_TYPE_IMAGE_VIEW:
                return "VK_OBJECT_TYPE_IMAGE_VIEW";
            case VK_OBJECT_TYPE_SAMPLER:
                return "VK_OBJECT_TYPE_SAMPLER";
            case VK_OBJECT_TYPE_PIPELINE:
                return "VK_OBJECT_TYPE_PIPELINE";
            case VK_OBJECT_TYPE_DESCRIPTOR_SET:
                return "VK_OBJECT_TYPE_DESCRIPTOR_SET";
            default:
                return "<unknown>";
            }
        }

        String EscapeAddressBindingText(const char *pText)
        {
            if (pText == nullptr || pText[0] == '\0')
            {
                return "<unnamed>";
            }

            StringBuilder builder;
            for (const unsigned char *pCharacter = reinterpret_cast<const unsigned char *>(pText);
                 *pCharacter != '\0';
                 ++pCharacter)
            {
                switch (*pCharacter)
                {
                case '\\':
                    builder.Append("\\\\");
                    break;
                case '\"':
                    builder.Append("\\\"");
                    break;
                case '\r':
                    builder.Append("\\r");
                    break;
                case '\n':
                    builder.Append("\\n");
                    break;
                default:
                    if (*pCharacter < 0x20 || *pCharacter == 0x7F)
                    {
                        builder.AppendFormat("\\x%02X", static_cast<uint32_t>(*pCharacter));
                    }
                    else
                    {
                        builder.Append(static_cast<char>(*pCharacter));
                    }
                    break;
                }
            }
            return builder.ToString();
        }
    }

    void VulkanDevice::InitializeAddressBindingDiagnostics()
    {
        // 開発の構成の中だけで動く診断(配布の構成には開発の資産のルートが無いので動かない)。
        const String assetDirectory = NorvesLib::Core::Platform::RuntimePaths::GetDevelopmentAssetDirectory();
        if (assetDirectory.empty())
        {
            NORVES_LOG_WARNING("VulkanDevice", "アドレスの束縛の診断を止めます: 開発の資産のルートがありません");
            return;
        }

        constexpr const char *assetsName = "Assets";
        const size_t assetsNameLength = 6;
        if (assetDirectory.size() <= assetsNameLength ||
            assetDirectory.substr(assetDirectory.size() - assetsNameLength) != assetsName ||
            (assetDirectory[assetDirectory.size() - assetsNameLength - 1] != '/' &&
             assetDirectory[assetDirectory.size() - assetsNameLength - 1] != '\\'))
        {
            NORVES_LOG_WARNING("VulkanDevice", "アドレスの束縛の診断を止めます: 開発の資産のルートが Assets で終わっていません");
            return;
        }

        const String repositoryRoot = assetDirectory.substr(0, assetDirectory.size() - assetsNameLength - 1);
        const String diagnosticsDirectory = repositoryRoot + "/build/Diagnostics";
        std::error_code errorCode;
        std::filesystem::create_directories(diagnosticsDirectory.c_str(), errorCode);
        if (errorCode)
        {
            NORVES_LOG_WARNING("VulkanDevice", "アドレスの束縛の診断を止めます: 診断のディレクトリを作れません");
            return;
        }

        const String diagnosticsPath = diagnosticsDirectory + "/VulkanAddressBindings.log";
        m_addressBindingDiagnosticsSink = FileStream::FileStream::Create(
            diagnosticsPath,
            FileStream::FileMode::Append,
            FileStream::FileAccess::Write);
        if (!m_addressBindingDiagnosticsSink || !m_addressBindingDiagnosticsSink->IsOpen())
        {
            m_addressBindingDiagnosticsSink.reset();
            NORVES_LOG_WARNING("VulkanDevice", "アドレスの束縛の診断を止めます: 診断のファイルを開けません");
            return;
        }

        m_addressBindingDiagnosticsSink->WriteString("schema=vulkan_device_address_binding_v1\r\n");
        m_addressBindingDiagnosticsSink->Flush();
    }

    void VulkanDevice::ShutdownAddressBindingDiagnostics()
    {
        NorvesLib::Thread::ScopedLock lock(m_addressBindingDiagnosticsMutex);
        if (m_addressBindingDiagnosticsSink && m_addressBindingDiagnosticsSink->IsOpen())
        {
            m_addressBindingDiagnosticsSink->Flush();
            m_addressBindingDiagnosticsSink->Close();
        }
        m_addressBindingDiagnosticsSink.reset();
    }

    const VkDeviceAddressBindingCallbackDataEXT *VulkanDevice::FindAddressBindingCallbackData(
        const VkDebugUtilsMessengerCallbackDataEXT &callbackData)
    {
        const VkBaseInStructure *pNext = reinterpret_cast<const VkBaseInStructure *>(callbackData.pNext);
        while (pNext != nullptr)
        {
            if (pNext->sType == VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT)
            {
                return reinterpret_cast<const VkDeviceAddressBindingCallbackDataEXT *>(pNext);
            }
            pNext = pNext->pNext;
        }
        return nullptr;
    }

    void VulkanDevice::RecordAddressBindingDiagnostic(
        const VkDebugUtilsMessengerCallbackDataEXT &callbackData,
        const VkDeviceAddressBindingCallbackDataEXT &addressBindingData)
    {
        NorvesLib::Thread::ScopedLock lock(m_addressBindingDiagnosticsMutex);
        if (!m_addressBindingDiagnosticsSink || !m_addressBindingDiagnosticsSink->IsOpen())
        {
            return;
        }

        const uint64_t baseAddress = static_cast<uint64_t>(addressBindingData.baseAddress);
        const uint64_t size = static_cast<uint64_t>(addressBindingData.size);
        const uint64_t endAddress = size > std::numeric_limits<uint64_t>::max() - baseAddress
                                        ? std::numeric_limits<uint64_t>::max()
                                        : baseAddress + size;
        StringBuilder line;
        line.AppendFormat(
            "event_id=%llu binding=%s base=0x%llX size=0x%llX end=0x%llX flags=0x%X internal_object=%u object_count=%u",
            static_cast<unsigned long long>(m_addressBindingDiagnosticsSequence++),
            GetAddressBindingTypeName(addressBindingData.bindingType),
            static_cast<unsigned long long>(baseAddress),
            static_cast<unsigned long long>(size),
            static_cast<unsigned long long>(endAddress),
            static_cast<uint32_t>(addressBindingData.flags),
            (addressBindingData.flags & VK_DEVICE_ADDRESS_BINDING_INTERNAL_OBJECT_BIT_EXT) != 0 ? 1U : 0U,
            callbackData.objectCount);

        if (callbackData.objectCount == 0)
        {
            line.Append(" object0_type=0 object0_type_name=\"<none>\" object0_handle=0x0 object0_name=\"<unnamed>\"");
        }
        else if (callbackData.pObjects == nullptr)
        {
            line.Append(" object0_type=0 object0_type_name=\"<unavailable>\" object0_handle=0x0 object0_name=\"<unnamed>\"");
        }
        else
        {
            for (uint32_t objectIndex = 0; objectIndex < callbackData.objectCount; ++objectIndex)
            {
                const VkDebugUtilsObjectNameInfoEXT &object = callbackData.pObjects[objectIndex];
                line.AppendFormat(
                    " object%u_type=%u object%u_type_name=\"%s\" object%u_handle=0x%llX object%u_name=\"%s\"",
                    objectIndex,
                    static_cast<uint32_t>(object.objectType),
                    objectIndex,
                    GetDebugObjectTypeName(object.objectType),
                    objectIndex,
                    static_cast<unsigned long long>(object.objectHandle),
                    objectIndex,
                    EscapeAddressBindingText(object.pObjectName).c_str());
            }
        }

        line.Append("\r\n");
        m_addressBindingDiagnosticsSink->WriteString(line.ToString());
        m_addressBindingDiagnosticsSink->Flush();
    }

#endif

    void VulkanDevice::SetDebugObjectName(vk::ObjectType objectType, uint64_t objectHandle, const char *pName)
    {
        if (!m_device || objectHandle == 0 || pName == nullptr || pName[0] == '\0')
        {
            return;
        }

        const PFN_vkSetDebugUtilsObjectNameEXT setDebugUtilsObjectName =
            reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
                VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(
                    static_cast<VkDevice>(m_device),
                    "vkSetDebugUtilsObjectNameEXT"));
        if (setDebugUtilsObjectName == nullptr)
        {
            return;
        }

        const VkDebugUtilsObjectNameInfoEXT nameInfo{
            VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
            nullptr,
            static_cast<VkObjectType>(objectType),
            objectHandle,
            pName};
        (void)setDebugUtilsObjectName(static_cast<VkDevice>(m_device), &nameInfo);
    }

    // デバッグコールバック
    VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDevice::DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
        VkDebugUtilsMessageTypeFlagsEXT messageType,
        const VkDebugUtilsMessengerCallbackDataEXT *pCallbackData,
        void *pUserData)
    {
        try
        {
            if ((messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0 &&
                pUserData != nullptr &&
                g_validationErrorCaptureActive.load(std::memory_order_acquire))
            {
                g_validationErrorCaptureHitCount.fetch_add(1, std::memory_order_relaxed);
            }

            if (pCallbackData != nullptr &&
                messageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
            {
                std::cerr << "Vulkanバリデーション: " << pCallbackData->pMessage << std::endl;
            }

#if defined(VK_EXT_device_address_binding_report)
            if (pCallbackData != nullptr && pUserData != nullptr &&
                (messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT) != 0)
            {
                const VkDeviceAddressBindingCallbackDataEXT *addressBindingData =
                    FindAddressBindingCallbackData(*pCallbackData);
                if (addressBindingData != nullptr)
                {
                    static_cast<VulkanDevice *>(pUserData)->RecordAddressBindingDiagnostic(
                        *pCallbackData,
                        *addressBindingData);
                }
            }
#else
            (void)messageType;
            (void)pUserData;
#endif
        }
        catch (...)
        {
        }

        return VK_FALSE;
    }

#include "VulkanBuffer.h"
#include "VulkanCommandList.h"
#include "VulkanTexture.h"
#include "VulkanSampler.h"
#include "VulkanShader.h"
#include "VulkanDescriptorSet.h"
#include "VulkanSwapChain.h"
#include "VulkanRenderPass.h"
#include "VulkanFramebuffer.h"
#include "VulkanPipeline.h"

    // IDeviceインターフェース実装
    BufferPtr VulkanDevice::CreateBuffer(const BufferDesc &desc)
    {
        auto buffer = MakeShared<VulkanBuffer>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
        return StaticPointerCast<IBuffer>(buffer);
    }

    AccelerationStructurePtr VulkanDevice::CreateAccelerationStructure(const AccelerationStructureDesc& desc)
    {
        if (!m_Capabilities.RayTracing.bAccelerationStructure ||
            !m_Capabilities.bBufferDeviceAddress || !IsValidAccelerationStructureDesc(desc))
        {
            return {};
        }

        auto accelerationStructure = MakeShared<VulkanAccelerationStructure>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}),
            desc);
        return StaticPointerCast<IAccelerationStructure>(accelerationStructure);
    }

    TexturePtr VulkanDevice::CreateTexture(const TextureDesc &desc)
    {
        // BC 形式は textureCompressionBC を有効にした論理デバイスでだけ作れる（CPU で展開する逃げ道は作らない）
        if (IsBlockCompressedFormat(desc.TextureFormat) && !m_Capabilities.bTextureCompressionBC)
        {
            NORVES_LOG_ERROR("Vulkan", "BCテクスチャを作れません: textureCompressionBC が有効ではありません name=%s",
                             desc.DebugName != nullptr ? desc.DebugName : "");
            return nullptr;
        }

        if (desc.bSparse && !ValidateSparseTextureDesc(desc))
        {
            return nullptr;
        }

        auto texture = MakeShared<VulkanTexture>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
        return StaticPointerCast<ITexture>(texture);
    }

    SamplerPtr VulkanDevice::CreateSampler(const SamplerDesc &desc)
    {
        auto sampler = MakeShared<VulkanSampler>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
        return StaticPointerCast<ISampler>(sampler);
    }

    ShaderPtr VulkanDevice::CreateShader(const ShaderDesc &desc)
    {
        auto shader = MakeShared<VulkanShader>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
        return StaticPointerCast<IShader>(shader);
    }

    CommandListPtr VulkanDevice::CreateCommandList()
    {
        auto commandList = MakeShared<VulkanCommandList>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}));
        return StaticPointerCast<ICommandList>(commandList);
    }

    SwapChainPtr VulkanDevice::CreateSwapChain(const SwapChainDesc &desc)
    {
        const bool bSwapchainColorSpaceExtension = HasOptionalExtension(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        PFN_vkSetHdrMetadataEXT pfnSetHdrMetadata = nullptr;
        if (HasOptionalExtension(VK_EXT_HDR_METADATA_EXTENSION_NAME, m_physicalDevice))
        {
            pfnSetHdrMetadata = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(
                VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(static_cast<VkDevice>(m_device), "vkSetHdrMetadataEXT"));
        }

        auto swapChain = MakeShared<VulkanSwapChain>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc, bSwapchainColorSpaceExtension, pfnSetHdrMetadata);
        return StaticPointerCast<ISwapChain>(swapChain);
    }

    namespace
    {
        // 鍵で持ち続ける物を、求められなくなってからこのフレーム数が経ったら手放す
        constexpr uint64_t ObjectCacheEvictAfterFrames = 8;

        template <typename TEnum>
        void AppendEnumKey(VariableArray<uint64_t> &key, TEnum value)
        {
            key.push_back(static_cast<uint64_t>(value));
        }

        void AppendFloatKey(VariableArray<uint64_t> &key, float value)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            key.push_back(bits);
        }

        void AppendPointerKey(VariableArray<uint64_t> &key, const void *pointer)
        {
            key.push_back(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pointer)));
        }

        void AppendAttachmentKey(VariableArray<uint64_t> &key, const AttachmentDesc &attachment)
        {
            AppendEnumKey(key, attachment.format);
            key.push_back(attachment.isDepthStencil ? 1u : 0u);
            key.push_back(attachment.clear ? 1u : 0u);
            for (const float value : attachment.clearColor)
            {
                AppendFloatKey(key, value);
            }
            for (const uint32_t value : attachment.clearColorUint)
            {
                key.push_back(value);
            }
            AppendFloatKey(key, attachment.clearDepth);
            key.push_back(attachment.clearStencil);
            AppendEnumKey(key, attachment.loadOp);
            AppendEnumKey(key, attachment.storeOp);
            AppendEnumKey(key, attachment.initialState);
            AppendEnumKey(key, attachment.finalState);
        }

        // レンダーパスは記述子の全部（形式・load/store・layout・クリア値）を鍵にする
        void AppendRenderPassKey(VariableArray<uint64_t> &key, const RenderPassDesc &desc)
        {
            key.push_back(desc.colorAttachments.size());
            for (const AttachmentDesc &attachment : desc.colorAttachments)
            {
                AppendAttachmentKey(key, attachment);
            }
            key.push_back(desc.hasDepthStencil ? 1u : 0u);
            if (desc.hasDepthStencil)
            {
                AppendAttachmentKey(key, desc.depthStencilAttachment);
            }
        }

        // レンダーパスの互換の条件（attachment の数・形式・サンプル数）を値で鍵にする。
        // Vulkan では pipeline と framebuffer は互換のレンダーパスならどれとでも使え、作成に使った
        // レンダーパスより長く生きてよい。アドレスで引くと、非所有で渡されたレンダーパスが破棄されて
        // アドレスが別の形式のレンダーパスに再利用されたとき、古い物が返ってしまう。
        // サンプル数は VulkanRenderPass が常に 1 で作るので鍵に入れない（MSAA を足したら入れる）。
        void AppendRenderPassCompatibilityKey(VariableArray<uint64_t> &key, const RenderPassPtr &renderPass)
        {
            if (!renderPass)
            {
                key.push_back(~0ull);
                return;
            }
            const RenderPassDesc &desc = static_cast<const VulkanRenderPass *>(renderPass.get())->GetDesc();
            key.push_back(desc.colorAttachments.size());
            for (const AttachmentDesc &attachment : desc.colorAttachments)
            {
                AppendEnumKey(key, attachment.format);
            }
            key.push_back(desc.hasDepthStencil ? 1u : 0u);
            if (desc.hasDepthStencil)
            {
                AppendEnumKey(key, desc.depthStencilAttachment.format);
            }
        }

        void AppendDescriptorSetLayoutsKey(VariableArray<uint64_t> &key,
                                           const VariableArray<DescriptorSetDesc> &layouts)
        {
            key.push_back(layouts.size());
            for (const DescriptorSetDesc &layout : layouts)
            {
                key.push_back(layout.bindings.size());
                for (const DescriptorBinding &binding : layout.bindings)
                {
                    key.push_back(binding.binding);
                    AppendEnumKey(key, binding.type);
                    AppendEnumKey(key, binding.stages);
                    key.push_back(binding.count);
                    key.push_back(binding.bUpdateAfterBind ? 1u : 0u);
                }
            }
        }

        void AppendStencilFaceKey(VariableArray<uint64_t> &key, const StencilFaceDesc &face)
        {
            AppendEnumKey(key, face.failOp);
            AppendEnumKey(key, face.passOp);
            AppendEnumKey(key, face.depthFailOp);
            AppendEnumKey(key, face.compareOp);
            key.push_back(face.compareMask);
            key.push_back(face.writeMask);
            key.push_back(face.reference);
        }

        // パイプラインは記述子の全部を鍵にする。シェーダーはアドレスで引く
        // （持ち続けるパイプラインが記述子の写しで生かすので、鍵がある間は使い回されない）。
        // レンダーパスはアドレスでなく互換の条件の値で引く（非所有で渡されることがあるため）
        void AppendGraphicsPipelineKey(VariableArray<uint64_t> &key, const GraphicsPipelineDesc &desc)
        {
            key.push_back(0x47u); // グラフィックスとコンピュートの鍵を分ける
            AppendPointerKey(key, desc.vertexShader.get());
            AppendPointerKey(key, desc.pixelShader.get());
            AppendPointerKey(key, desc.geometryShader.get());
            AppendPointerKey(key, desc.hullShader.get());
            AppendPointerKey(key, desc.domainShader.get());
            key.push_back(desc.vertexBindings.size());
            for (const VertexBindingDesc &binding : desc.vertexBindings)
            {
                key.push_back(binding.binding);
                key.push_back(binding.stride);
                AppendEnumKey(key, binding.inputRate);
            }
            key.push_back(desc.vertexAttributes.size());
            for (const VertexAttributeDesc &attribute : desc.vertexAttributes)
            {
                key.push_back(attribute.location);
                key.push_back(attribute.binding);
                AppendEnumKey(key, attribute.format);
                key.push_back(attribute.offset);
            }
            AppendEnumKey(key, desc.primitiveTopology);
            key.push_back(desc.patchControlPoints);

            const RasterState &raster = desc.rasterState;
            AppendEnumKey(key, raster.polygonMode);
            AppendEnumKey(key, raster.cullMode);
            AppendEnumKey(key, raster.frontFace);
            key.push_back(raster.depthClampEnable ? 1u : 0u);
            key.push_back(raster.depthBiasEnable ? 1u : 0u);
            AppendFloatKey(key, raster.depthBiasConstantFactor);
            AppendFloatKey(key, raster.depthBiasClamp);
            AppendFloatKey(key, raster.depthBiasSlopeFactor);
            AppendFloatKey(key, raster.lineWidth);

            const DepthStencilState &depthStencil = desc.depthStencilState;
            key.push_back(depthStencil.depthTestEnable ? 1u : 0u);
            key.push_back(depthStencil.depthWriteEnable ? 1u : 0u);
            AppendEnumKey(key, depthStencil.depthCompareOp);
            key.push_back(depthStencil.depthBoundsTestEnable ? 1u : 0u);
            key.push_back(depthStencil.stencilTestEnable ? 1u : 0u);
            AppendStencilFaceKey(key, depthStencil.frontFace);
            AppendStencilFaceKey(key, depthStencil.backFace);

            key.push_back(desc.blendState.attachments.size());
            for (const BlendAttachmentDesc &blend : desc.blendState.attachments)
            {
                key.push_back(blend.blendEnable ? 1u : 0u);
                AppendEnumKey(key, blend.srcColorBlendFactor);
                AppendEnumKey(key, blend.dstColorBlendFactor);
                AppendEnumKey(key, blend.colorBlendOp);
                AppendEnumKey(key, blend.srcAlphaBlendFactor);
                AppendEnumKey(key, blend.dstAlphaBlendFactor);
                AppendEnumKey(key, blend.alphaBlendOp);
                AppendEnumKey(key, blend.colorWriteMask);
            }
            for (const float value : desc.blendState.blendConstants)
            {
                AppendFloatKey(key, value);
            }

            AppendRenderPassCompatibilityKey(key, desc.renderPass);
            AppendDescriptorSetLayoutsKey(key, desc.descriptorSetLayouts);
        }

        void AppendComputePipelineKey(VariableArray<uint64_t> &key, const ComputePipelineDesc &desc)
        {
            key.push_back(0x43u);
            AppendPointerKey(key, desc.computeShader.get());
            AppendDescriptorSetLayoutsKey(key, desc.descriptorSetLayouts);
        }

        // フレームバッファはレンダーパスと attachment の view の組（テクスチャの ID と layer）・大きさを鍵にする。
        // Vulkan のテクスチャでない attachment があれば false（持ち続けずにその場で作る）。
        // レンダーパスはアドレス（GetRenderPass で同じ物を返すため）に加えて互換の条件の値も入れ、
        // 非所有で渡されたレンダーパスのアドレスが再利用されても、互換でない物は返さない
        bool TryAppendFramebufferKey(VariableArray<uint64_t> &key, const FramebufferDesc &desc)
        {
            AppendPointerKey(key, desc.renderPass.get());
            AppendRenderPassCompatibilityKey(key, desc.renderPass);
            key.push_back(desc.width);
            key.push_back(desc.height);
            key.push_back(desc.colorTargets.size());
            for (const TexturePtr &target : desc.colorTargets)
            {
                const VulkanTexture *const texture = dynamic_cast<const VulkanTexture *>(target.get());
                if (!texture)
                {
                    return false;
                }
                key.push_back(texture->GetObjectCacheId());
            }
            if (desc.depthStencilTarget)
            {
                const VulkanTexture *const texture =
                    dynamic_cast<const VulkanTexture *>(desc.depthStencilTarget.get());
                if (!texture)
                {
                    return false;
                }
                key.push_back(texture->GetObjectCacheId());
                key.push_back(desc.depthStencilArrayLayer);
            }
            else
            {
                key.push_back(0u);
            }
            return true;
        }

        uint64_t HashObjectCacheKey(const VariableArray<uint64_t> &key)
        {
            // FNV-1a（語ごと）
            uint64_t hash = 14695981039346656037ull;
            for (const uint64_t word : key)
            {
                hash = (hash ^ word) * 1099511628211ull;
            }
            return hash;
        }
    } // namespace

    template <typename TObject, typename TCreate>
    TSharedPtr<TObject> VulkanDevice::FindOrCreateCachedObject(ObjectCacheKind kind,
                                                               const VariableArray<uint64_t> &key,
                                                               TCreate &&create)
    {
        const uint64_t hash = HashObjectCacheKey(key);
        UnorderedMap<uint64_t, VariableArray<ObjectCacheEntry>> &cache = m_objectCache[static_cast<size_t>(kind)];
        {
            Thread::ScopedLock lock(m_objectCacheMutex);
            const auto it = cache.find(hash);
            if (it != cache.end())
            {
                for (ObjectCacheEntry &entry : it->second)
                {
                    if (entry.Key == key)
                    {
                        entry.LastUsedFrame = m_objectCacheFrame;
                        switch (kind)
                        {
                        case ObjectCacheKind::RenderPass: ++m_objectCacheStats.ReusedRenderPasses; break;
                        case ObjectCacheKind::Framebuffer: ++m_objectCacheStats.ReusedFramebuffers; break;
                        default: ++m_objectCacheStats.ReusedPipelines; break;
                        }
                        return StaticPointerCast<TObject>(entry.Object);
                    }
                }
            }
        }

        // 作るのはロックの外（パイプラインの作成は重いので、ほかのスレッドの引きを止めない）
        TSharedPtr<TObject> created = create();

        Thread::ScopedLock lock(m_objectCacheMutex);
        switch (kind)
        {
        case ObjectCacheKind::RenderPass: ++m_objectCacheStats.CreatedRenderPasses; break;
        case ObjectCacheKind::Framebuffer: ++m_objectCacheStats.CreatedFramebuffers; break;
        default: ++m_objectCacheStats.CreatedPipelines; break;
        }
        if (!created)
        {
            return created;
        }
        VariableArray<ObjectCacheEntry> &entries = cache[hash];
        for (ObjectCacheEntry &entry : entries)
        {
            if (entry.Key == key)
            {
                // 同時にほかのスレッドが作って持った。作った分は捨てる（ロックを外した後に破棄される）
                entry.LastUsedFrame = m_objectCacheFrame;
                return StaticPointerCast<TObject>(entry.Object);
            }
        }
        ObjectCacheEntry entry;
        entry.Key = key;
        entry.Object = created;
        entry.LastUsedFrame = m_objectCacheFrame;
        entries.push_back(std::move(entry));
        ++m_objectCacheStats.Entries;
        return created;
    }

    RenderPassPtr VulkanDevice::CreateRenderPass(const RenderPassDesc &desc)
    {
        VariableArray<uint64_t> key;
        AppendRenderPassKey(key, desc);
        return FindOrCreateCachedObject<IRenderPass>(
            ObjectCacheKind::RenderPass,
            key,
            [this, &desc]()
            {
                auto renderPass = MakeShared<VulkanRenderPass>(
                    TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
                return StaticPointerCast<IRenderPass>(renderPass);
            });
    }

    FramebufferPtr VulkanDevice::CreateFramebuffer(const FramebufferDesc &desc)
    {
        const auto create = [this, &desc]()
        {
            auto framebuffer = MakeShared<VulkanFramebuffer>(
                TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
            return StaticPointerCast<IFramebuffer>(framebuffer);
        };
        VariableArray<uint64_t> key;
        if (!TryAppendFramebufferKey(key, desc))
        {
            {
                Thread::ScopedLock lock(m_objectCacheMutex);
                ++m_objectCacheStats.CreatedFramebuffers;
            }
            return create();
        }
        return FindOrCreateCachedObject<IFramebuffer>(ObjectCacheKind::Framebuffer, key, create);
    }

    PipelinePtr VulkanDevice::CreateGraphicsPipeline(const GraphicsPipelineDesc& desc)
    {
        const auto findOrCreate = [this](const GraphicsPipelineDesc& pipelineDesc)
        {
            VariableArray<uint64_t> key;
            AppendGraphicsPipelineKey(key, pipelineDesc);
            return FindOrCreateCachedObject<IPipeline>(
                ObjectCacheKind::Pipeline,
                key,
                [this, &pipelineDesc]()
                {
                    auto pipeline = MakeShared<VulkanGraphicsPipeline>(
                        TSharedPtr<VulkanDevice>(this, [](VulkanDevice*) {}), pipelineDesc);
                    return StaticPointerCast<IPipeline>(pipeline);
                });
        };

        if (m_enabledDeviceFeatures.fillModeNonSolid != VK_TRUE && desc.rasterState.polygonMode != PolygonMode::Fill)
        {
            GraphicsPipelineDesc fillDesc = desc;
            fillDesc.rasterState.polygonMode = PolygonMode::Fill;
            return findOrCreate(fillDesc);
        }
        return findOrCreate(desc);
    }

    PipelinePtr VulkanDevice::CreateComputePipeline(const ComputePipelineDesc &desc)
    {
        VariableArray<uint64_t> key;
        AppendComputePipelineKey(key, desc);
        return FindOrCreateCachedObject<IPipeline>(
            ObjectCacheKind::Pipeline,
            key,
            [this, &desc]()
            {
                auto pipeline = MakeShared<VulkanComputePipeline>(
                    TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
                return StaticPointerCast<IPipeline>(pipeline);
            });
    }

    void VulkanDevice::AdvanceObjectCacheFrame()
    {
#if NORVES_ENABLE_STATS
        // 単発の提出の集計の描画フレームを進め、呼んだスレッドを render と呼ぶ
        AdvanceImmediateSubmitFrame();
#endif
        // 手放す物はロックの外で破棄する（破棄は遅らせる破棄の列へ積まれ、提出の完了まで遅れる）
        VariableArray<TSharedPtr<void>> released;
        {
            Thread::ScopedLock lock(m_objectCacheMutex);
            ++m_objectCacheFrame;
            for (UnorderedMap<uint64_t, VariableArray<ObjectCacheEntry>> &cache : m_objectCache)
            {
                for (auto it = cache.begin(); it != cache.end();)
                {
                    VariableArray<ObjectCacheEntry> &entries = it->second;
                    for (size_t index = 0; index < entries.size();)
                    {
                        ObjectCacheEntry &entry = entries[index];
                        // 数フレーム求められず、デバイスのほかに持ち手が無い物だけ手放す
                        // （パスが持っている物は、次に求められたときに同じ物を返せるよう残す）
                        if (m_objectCacheFrame - entry.LastUsedFrame >= ObjectCacheEvictAfterFrames &&
                            entry.Object.use_count() == 1)
                        {
                            released.push_back(std::move(entry.Object));
                            entries.erase(entries.begin() + static_cast<ptrdiff_t>(index));
                            ++m_objectCacheStats.Evicted;
                            --m_objectCacheStats.Entries;
                            continue;
                        }
                        ++index;
                    }
                    it = entries.empty() ? cache.erase(it) : std::next(it);
                }
            }
        }
        released.clear();
    }

    void VulkanDevice::ReleaseObjectCache()
    {
        VariableArray<TSharedPtr<void>> released;
        {
            Thread::ScopedLock lock(m_objectCacheMutex);
            for (UnorderedMap<uint64_t, VariableArray<ObjectCacheEntry>> &cache : m_objectCache)
            {
                for (auto &[hash, entries] : cache)
                {
                    (void)hash;
                    for (ObjectCacheEntry &entry : entries)
                    {
                        released.push_back(std::move(entry.Object));
                    }
                }
                cache.clear();
            }
            m_objectCacheStats.Evicted += m_objectCacheStats.Entries;
            m_objectCacheStats.Entries = 0;
        }
        released.clear();
    }

    ObjectCacheStats VulkanDevice::GetObjectCacheStats() const
    {
        Thread::ScopedLock lock(m_objectCacheMutex);
        return m_objectCacheStats;
    }

    PipelinePtr VulkanDevice::CreateRayTracingPipeline(const RayTracingPipelineDesc& desc)
    {
        if (!m_Capabilities.RayTracing.bRayTracingPipeline ||
            !m_Capabilities.bBufferDeviceAddress || !IsValidRayTracingPipelineDesc(desc))
        {
            return {};
        }

        auto pipeline = MakeShared<VulkanRayTracingPipeline>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}), desc);
        return StaticPointerCast<IPipeline>(pipeline);
    }

    // ResourceBindTypeからDescriptorTypeへの変換ヘルパー
    DescriptorType VulkanDevice::ConvertResourceBindType(ResourceBindType type)
    {
        switch (type)
        {
        case ResourceBindType::ConstantBuffer:
            return DescriptorType::UniformBuffer;
        case ResourceBindType::Texture:
            return DescriptorType::SampledImage;
        case ResourceBindType::Sampler:
            return DescriptorType::Sampler;
        case ResourceBindType::CombinedImageSampler:
            return DescriptorType::CombinedImageSampler;
        case ResourceBindType::RWTexture:
            return DescriptorType::StorageImage;
        case ResourceBindType::RWBuffer:
            return DescriptorType::StorageBuffer;
        case ResourceBindType::StructuredBuffer:
            return DescriptorType::StorageBuffer;
        case ResourceBindType::AccelerationStructure:
            return DescriptorType::AccelerationStructure;
        default:
            return DescriptorType::UniformBuffer;
        }
    }

    bool VulkanDevice::IsWithinDescriptorArrayLimits(const VariableArray<DescriptorSetDesc> &sets,
                                                     uint32_t fragmentColorAttachmentCount) const
    {
        const DescriptorUpdateAfterBindCapabilities &updateAfterBind = m_Capabilities.DescriptorUpdateAfterBind;
        bool bHasUpdateAfterBindSet = false;
        bool bHasStandardArrayBinding = false;
        for (const DescriptorSetDesc &set : sets)
        {
            bool bSetUpdateAfterBind = false;
            bool bSetHasArrayBinding = false;
            for (const DescriptorBinding &binding : set.bindings)
            {
                if (binding.bUpdateAfterBind)
                {
                    if (!updateAfterBind.bSupported || binding.type != ResourceBindType::CombinedImageSampler)
                    {
                        return false;
                    }
                    bSetUpdateAfterBind = true;
                }
                bSetHasArrayBinding = bSetHasArrayBinding || binding.count > 1u;
            }
            bHasUpdateAfterBindSet = bHasUpdateAfterBindSet || bSetUpdateAfterBind;
            bHasStandardArrayBinding = bHasStandardArrayBinding || (!bSetUpdateAfterBind && bSetHasArrayBinding);
        }
        if (!bHasStandardArrayBinding && !bHasUpdateAfterBindSet)
        {
            return true;
        }

        const auto checkLimits = [&](bool bSkipUpdateAfterBindSets,
                                     uint32_t maxPerStageSamplers,
                                     uint32_t maxPerStageSampledImages,
                                     uint32_t maxPerStageResources,
                                     uint32_t maxSetSamplers,
                                     uint32_t maxSetSampledImages)
        {
            const auto shouldSkipSet = [bSkipUpdateAfterBindSets](const DescriptorSetDesc &set)
            {
                return bSkipUpdateAfterBindSets &&
                       std::any_of(set.bindings.begin(), set.bindings.end(),
                                   [](const DescriptorBinding &binding) { return binding.bUpdateAfterBind; });
            };
            const ShaderStage stages[] = {
                ShaderStage::Vertex, ShaderStage::Hull, ShaderStage::Domain, ShaderStage::Geometry,
                ShaderStage::Pixel, ShaderStage::Compute, ShaderStage::RayGen, ShaderStage::Miss,
                ShaderStage::ClosestHit, ShaderStage::AnyHit, ShaderStage::Intersection,
                ShaderStage::Callable};
            uint64_t totalSamplers = 0u;
            uint64_t totalSampledImages = 0u;
            for (const DescriptorSetDesc &set : sets)
            {
                if (shouldSkipSet(set))
                {
                    continue;
                }
                for (const DescriptorBinding &binding : set.bindings)
                {
                    if (binding.type == ResourceBindType::CombinedImageSampler ||
                        binding.type == ResourceBindType::Sampler)
                    {
                        totalSamplers += binding.count;
                    }
                    if (binding.type == ResourceBindType::CombinedImageSampler ||
                        binding.type == ResourceBindType::Texture)
                    {
                        totalSampledImages += binding.count;
                    }
                }
            }
            if (totalSamplers > maxSetSamplers ||
                totalSampledImages > maxSetSampledImages)
            {
                return false;
            }

            for (ShaderStage stage : stages)
            {
                uint64_t stageSamplers = 0u;
                uint64_t stageSampledImages = 0u;
                // 単独サンプラーと加速構造を除き、フラグメント段ではカラーアタッチメント数を加える。
                uint64_t stageResources = stage == ShaderStage::Pixel ? fragmentColorAttachmentCount : 0u;
                for (const DescriptorSetDesc &set : sets)
                {
                    if (shouldSkipSet(set))
                    {
                        continue;
                    }
                    for (const DescriptorBinding &binding : set.bindings)
                    {
                        if ((binding.stages & stage) == ShaderStage::None)
                        {
                            continue;
                        }
                        if (binding.type != ResourceBindType::Sampler &&
                            binding.type != ResourceBindType::AccelerationStructure)
                        {
                            stageResources += binding.count;
                        }
                        if (binding.type == ResourceBindType::CombinedImageSampler ||
                            binding.type == ResourceBindType::Sampler)
                        {
                            stageSamplers += binding.count;
                        }
                        if (binding.type == ResourceBindType::CombinedImageSampler ||
                            binding.type == ResourceBindType::Texture)
                        {
                            stageSampledImages += binding.count;
                        }
                    }
                }
                if (stageSamplers > maxPerStageSamplers ||
                    stageSampledImages > maxPerStageSampledImages ||
                    stageResources > maxPerStageResources)
                {
                    return false;
                }
            }
            return true;
        };

        const vk::PhysicalDeviceLimits &limits = m_deviceProperties.limits;
        // 通常の上限には update-after-bind の印が無いセットだけを数える。
        if ((bHasStandardArrayBinding || bHasUpdateAfterBindSet) &&
            !checkLimits(bHasUpdateAfterBindSet,
                         limits.maxPerStageDescriptorSamplers,
                         limits.maxPerStageDescriptorSampledImages,
                         limits.maxPerStageResources,
                         limits.maxDescriptorSetSamplers,
                         limits.maxDescriptorSetSampledImages))
        {
            return false;
        }

        // update-after-bind の上限には印の有無にかかわらず全セットを数える。
        return !bHasUpdateAfterBindSet ||
               checkLimits(false,
                           updateAfterBind.MaxPerStageSamplers,
                           updateAfterBind.MaxPerStageSampledImages,
                           updateAfterBind.MaxPerStageResources,
                           updateAfterBind.MaxSetSamplers,
                           updateAfterBind.MaxSetSampledImages);
    }

    DescriptorSetPtr VulkanDevice::CreateDescriptorSet(const DescriptorSetDesc &desc)
    {
        // DescriptorBindingをDescriptorBindingDescに変換
        VariableArray<DescriptorBindingDesc> bindingDescs;
        VariableArray<uint32_t> updateAfterBindBindings;
        bindingDescs.reserve(desc.bindings.size());
        for (const auto &binding : desc.bindings)
        {
            DescriptorBindingDesc bindingDesc;
            bindingDesc.binding = binding.binding;
            bindingDesc.type = ConvertResourceBindType(binding.type);
            bindingDesc.stages = binding.stages;
            bindingDesc.count = binding.count;
            if (!IsSupportedDescriptorBindingCount(binding))
            {
                NORVES_LOG_ERROR("VulkanDevice",
                                 "ディスクリプタの binding %u の要素数 %u は扱えません",
                                 binding.binding,
                                 binding.count);
                return nullptr;
            }
            bindingDescs.push_back(bindingDesc);
            if (binding.bUpdateAfterBind)
            {
                updateAfterBindBindings.push_back(binding.binding);
            }
        }

        const bool bUpdateAfterBind = !updateAfterBindBindings.empty();
        if (bUpdateAfterBind && !GetCapabilities().DescriptorUpdateAfterBind.bSupported)
        {
            NORVES_LOG_ERROR("VulkanDevice", "このデバイスはディスクリプタの update-after-bind に対応していません");
            return nullptr;
        }
        {
            VariableArray<DescriptorSetDesc> sets;
            sets.push_back(desc);
            if (!IsWithinDescriptorArrayLimits(sets))
            {
                NORVES_LOG_ERROR("VulkanDevice",
                                 "ディスクリプタセットの配列が物理デバイスの記述子の上限を超えています");
                return nullptr;
            }
        }

        if (bUpdateAfterBind)
        {
            try
            {
                const TSharedPtr<VulkanDevice> device(this, [](VulkanDevice *) {});
                auto layout = MakeShared<VulkanDescriptorSetLayout>(device, bindingDescs, updateAfterBindBindings);
                auto pool = MakeShared<VulkanDescriptorPool>(device, 10, bindingDescs, bUpdateAfterBind);
                auto descriptorSet = MakeShared<VulkanDescriptorSet>(device, desc, layout, pool);
                return StaticPointerCast<IDescriptorSet>(descriptorSet);
            }
            catch (const std::exception &exception)
            {
                NORVES_LOG_ERROR("VulkanDevice",
                                 "update-after-bind のディスクリプタセットを作れません（%s）",
                                 exception.what());
                return nullptr;
            }
        }

        // ディスクリプタセットレイアウトの作成
        auto layout = MakeShared<VulkanDescriptorSetLayout>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}),
            bindingDescs);

        // ディスクリプタプールの作成（配列bindingは要素数ぶんの容量を確保する）
        auto pool = MakeShared<VulkanDescriptorPool>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}),
            10, // 10セット分のプールを作成
            bindingDescs);

        // VulkanDescriptorSetの作成
        auto descriptorSet = MakeShared<VulkanDescriptorSet>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}),
            desc,
            layout,
            pool);
        return StaticPointerCast<IDescriptorSet>(descriptorSet);
    }

    DescriptorSetLayoutPtr VulkanDevice::GetOrCreateDescriptorSetLayout(const DescriptorSetDesc &desc)
    {
        VariableArray<DescriptorBindingDesc> bindingDescs;
        VariableArray<uint32_t> updateAfterBindBindings;
        bindingDescs.reserve(desc.bindings.size());
        for (const auto &binding : desc.bindings)
        {
            if (!IsSupportedDescriptorBindingCount(binding))
            {
                NORVES_LOG_ERROR("VulkanDevice",
                                 "共有のディスクリプタセットレイアウトの binding %u の要素数 %u は扱えません",
                                 binding.binding,
                                 binding.count);
                return nullptr;
            }
            DescriptorBindingDesc bindingDesc;
            bindingDesc.binding = binding.binding;
            bindingDesc.type = ConvertResourceBindType(binding.type);
            bindingDesc.stages = binding.stages;
            bindingDesc.count = binding.count;
            bindingDescs.push_back(bindingDesc);
            if (binding.bUpdateAfterBind)
            {
                updateAfterBindBindings.push_back(binding.binding);
            }
        }

        const bool bUpdateAfterBind = !updateAfterBindBindings.empty();
        if (bUpdateAfterBind && !GetCapabilities().DescriptorUpdateAfterBind.bSupported)
        {
            NORVES_LOG_ERROR("VulkanDevice", "このデバイスはディスクリプタの update-after-bind に対応していません");
            return nullptr;
        }
        {
            VariableArray<DescriptorSetDesc> sets;
            sets.push_back(desc);
            if (!IsWithinDescriptorArrayLimits(sets))
            {
                NORVES_LOG_ERROR("VulkanDevice",
                                 "共有のディスクリプタセットレイアウトの配列が物理デバイスの記述子の上限を超えています");
                return nullptr;
            }
        }

        // 形の並びは binding の順にそろえる（並べる順だけが違う作成情報は同じレイアウトにする）。
        // 型は Vulkan の記述子の型へ写した後の値で比べる（RWBuffer と StructuredBuffer は同じ形）
        std::sort(bindingDescs.begin(), bindingDescs.end(),
                  [](const DescriptorBindingDesc &lhs, const DescriptorBindingDesc &rhs)
                  { return lhs.binding < rhs.binding; });
        std::sort(updateAfterBindBindings.begin(), updateAfterBindBindings.end());
        VariableArray<uint32_t> signature;
        signature.reserve(bindingDescs.size() * 5);
        uint64_t hash = 14695981039346656037ull;
        for (const DescriptorBindingDesc &bindingDesc : bindingDescs)
        {
            const bool bBindingUpdateAfterBind = std::binary_search(
                updateAfterBindBindings.begin(), updateAfterBindBindings.end(), bindingDesc.binding);
            const uint32_t values[5] = {bindingDesc.binding,
                                        static_cast<uint32_t>(bindingDesc.type),
                                        static_cast<uint32_t>(bindingDesc.stages),
                                        bindingDesc.count,
                                        bBindingUpdateAfterBind ? 1u : 0u};
            for (const uint32_t value : values)
            {
                signature.push_back(value);
                hash = (hash ^ value) * 1099511628211ull;
            }
        }

        Thread::ScopedLock lock(m_sharedDescriptorLayoutMutex);
        VariableArray<TSharedPtr<VulkanSharedDescriptorSetLayout>> &candidates = m_sharedDescriptorLayouts[hash];
        for (const TSharedPtr<VulkanSharedDescriptorSetLayout> &candidate : candidates)
        {
            if (candidate->GetSignature() == signature)
            {
                return StaticPointerCast<IDescriptorSetLayout>(candidate);
            }
        }

        TSharedPtr<VulkanDescriptorSetLayout> layout;
        try
        {
            const TSharedPtr<VulkanDevice> device(this, [](VulkanDevice *) {});
            layout = bUpdateAfterBind
                         ? MakeShared<VulkanDescriptorSetLayout>(device, bindingDescs, updateAfterBindBindings)
                         : MakeShared<VulkanDescriptorSetLayout>(device, bindingDescs);
        }
        catch (const std::exception &exception)
        {
            NORVES_LOG_ERROR("VulkanDevice", "共有のディスクリプタセットレイアウトを作れません: %s", exception.what());
            return nullptr;
        }
        auto sharedLayout = MakeShared<VulkanSharedDescriptorSetLayout>(desc, layout, signature);
        candidates.push_back(sharedLayout);
        return StaticPointerCast<IDescriptorSetLayout>(sharedLayout);
    }

    FrameDescriptorAllocatorPtr VulkanDevice::CreateFrameDescriptorAllocator(const FrameDescriptorPoolCapacity &capacity)
    {
        auto allocator = MakeShared<VulkanFrameDescriptorAllocator>(
            TSharedPtr<VulkanDevice>(this, [](VulkanDevice *) {}),
            capacity);
        return StaticPointerCast<IFrameDescriptorAllocator>(allocator);
    }

    void VulkanDevice::ReleaseSharedDescriptorLayouts(bool bDestroyHandles) noexcept
    {
        Thread::ScopedLock lock(m_sharedDescriptorLayoutMutex);
        for (auto &[hash, layouts] : m_sharedDescriptorLayouts)
        {
            (void)hash;
            for (const TSharedPtr<VulkanSharedDescriptorSetLayout> &layout : layouts)
            {
                // まだ誰かが持っていても、デバイスより後にハンドルを触らないよう今ここで手放す
                if (bDestroyHandles)
                {
                    layout->GetLayout()->ReleaseHandle();
                }
                else
                {
                    layout->GetLayout()->DetachHandle();
                }
            }
        }
        m_sharedDescriptorLayouts.clear();
    }

    void VulkanDevice::WaitIdle()
    {
        // 遅延資源の解放中に最後の参照が消えても、この呼び出しが戻るまではデバイスを保持する。
        TSharedPtr<VulkanDevice> deviceLifetimeGuard = FindVulkanDeviceOwner(this);
        (void)deviceLifetimeGuard;

        (void)WaitIdleInternal();
    }

    VkResult VulkanDevice::WaitIdleInternal() noexcept
    {
        g_waitIdleCallCount.fetch_add(1, std::memory_order_relaxed);
        VkResult result = VK_SUCCESS;
        VariableArray<DeferredDestroyEntry> idleCompleted;
        if (g_waitIdleFailureDevice == this && g_waitIdleFailuresRemaining > 0)
        {
            --g_waitIdleFailuresRemaining;
            ++g_waitIdleFailureHitCount;
            result = VK_ERROR_OUT_OF_HOST_MEMORY;
            if (g_waitIdleFailuresRemaining == 0)
            {
                g_waitIdleFailureDevice = nullptr;
            }
        }
        else
        {
            // vkDeviceWaitIdle は全キューの外部同期を要求するので、提出・プレゼントと同じミューテックスの下で待つ
            Thread::ScopedLock queueLock(m_sparseBindMutex);
            result = WaitIdleWithoutResultCheck(m_device, "VulkanDevice::WaitIdle");
            if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST)
            {
                // 破棄してよい分はキューロックを持ったまま退避する。手放した後に別のスレッドが出す提出と、
                // その提出のために積まれるハンドルを巻き込まない。
                // 記録中のフレームが無ければ列を全部退避する（次に提出する通し番号で積んだ分も、もう記録に載らない）。
                // 記録中なら、その記録が提出される通し番号（次に提出する通し番号）で積んだ分だけを残し、
                // その提出の完了の通知で破棄する。提出の通知は提出の後に来るので、
                // 次に提出する通し番号は実際の提出より先へ進まず、記録中の印も提出の後まで消えない。
                Thread::ScopedLock lock(m_deferredDestroyMutex);
                if (!m_bDeferredDestroyFrameRecording)
                {
                    TakeCompletedDeferredDestroyEntriesLocked(UINT64_MAX, idleCompleted);
                }
                else if (m_deferredDestroyNextSerial > 0)
                {
                    TakeCompletedDeferredDestroyEntriesLocked(m_deferredDestroyNextSerial - 1, idleCompleted);
                }
            }
        }
        if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST)
        {
            ReleaseDeferredSingleTimeCommandBuffers(m_device);
            ReleaseDeferredVulkanTextureUpdateStagingResourcesForDevice(m_device);
            for (const DeferredDestroyEntry &entry : idleCompleted)
            {
                DestroyDeferredHandle(entry.Kind, entry.Handle);
            }
        }
        if (result == VK_ERROR_DEVICE_LOST)
        {
            ReportDeviceFaultOnce();
        }
        return result;
    }

    namespace
    {
        template <typename THandle>
        uint64_t ToDeferredDestroyHandle(THandle handle) noexcept
        {
            return reinterpret_cast<uint64_t>(static_cast<typename THandle::CType>(handle));
        }

        template <typename THandle>
        THandle FromDeferredDestroyHandle(uint64_t handle) noexcept
        {
            return THandle(reinterpret_cast<typename THandle::CType>(handle));
        }

        // 定期の統計のログを出す、完了の通知の間隔
        constexpr uint64_t kDeferredDestroyStatsLogInterval = 600;
    } // namespace

    void VulkanDevice::DeferDestroy(vk::Framebuffer handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::Framebuffer, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::RenderPass handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::RenderPass, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::Pipeline handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::Pipeline, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::PipelineLayout handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::PipelineLayout, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::DescriptorSetLayout handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::DescriptorSetLayout, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::DescriptorPool handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::DescriptorPool, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::Sampler handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::Sampler, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::Buffer handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::Buffer, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::Image handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::Image, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::ImageView handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::ImageView, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferDestroy(vk::AccelerationStructureKHR handle) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::AccelerationStructure, ToDeferredDestroyHandle(handle));
    }

    void VulkanDevice::DeferFree(vk::DeviceMemory handle, uint64_t sizeBytes) noexcept
    {
        EnqueueDeferredDestroy(DeferredDestroyKind::Memory, ToDeferredDestroyHandle(handle), sizeBytes);
    }

    void VulkanDevice::EnqueueDeferredDestroy(DeferredDestroyKind kind, uint64_t handle, uint64_t memoryBytes) noexcept
    {
        if (handle == 0 || !m_device)
        {
            return;
        }
        {
            Thread::ScopedLock lock(m_deferredDestroyMutex);
            if (m_deferredDestroyTrackerCount > 0)
            {
                m_deferredDestroyQueue.push_back(
                    DeferredDestroyEntry{kind, handle, m_deferredDestroyNextSerial, memoryBytes});
                ++m_deferredDestroyEnqueuedCount;
                m_deferredDestroyPendingMemoryBytes += memoryBytes;
                if (m_deferredDestroyPendingMemoryBytes > m_deferredDestroyMaxPendingMemoryBytes)
                {
                    m_deferredDestroyMaxPendingMemoryBytes = m_deferredDestroyPendingMemoryBytes;
                }
                return;
            }
            ++m_deferredDestroyImmediateCount;
        }
        DestroyDeferredHandle(kind, handle);
    }

    void VulkanDevice::DestroyDeferredHandle(DeferredDestroyKind kind, uint64_t handle) noexcept
    {
        switch (kind)
        {
        case DeferredDestroyKind::Framebuffer:
            m_device.destroyFramebuffer(FromDeferredDestroyHandle<vk::Framebuffer>(handle));
            break;
        case DeferredDestroyKind::RenderPass:
            m_device.destroyRenderPass(FromDeferredDestroyHandle<vk::RenderPass>(handle));
            break;
        case DeferredDestroyKind::Pipeline:
            m_device.destroyPipeline(FromDeferredDestroyHandle<vk::Pipeline>(handle));
            break;
        case DeferredDestroyKind::PipelineLayout:
            m_device.destroyPipelineLayout(FromDeferredDestroyHandle<vk::PipelineLayout>(handle));
            break;
        case DeferredDestroyKind::DescriptorSetLayout:
            m_device.destroyDescriptorSetLayout(FromDeferredDestroyHandle<vk::DescriptorSetLayout>(handle));
            break;
        case DeferredDestroyKind::DescriptorPool:
            m_device.destroyDescriptorPool(FromDeferredDestroyHandle<vk::DescriptorPool>(handle));
            break;
        case DeferredDestroyKind::Sampler:
            m_device.destroySampler(FromDeferredDestroyHandle<vk::Sampler>(handle));
            break;
        case DeferredDestroyKind::Buffer:
            m_device.destroyBuffer(FromDeferredDestroyHandle<vk::Buffer>(handle));
            break;
        case DeferredDestroyKind::Image:
            m_device.destroyImage(FromDeferredDestroyHandle<vk::Image>(handle));
            break;
        case DeferredDestroyKind::ImageView:
            m_device.destroyImageView(FromDeferredDestroyHandle<vk::ImageView>(handle));
            break;
        case DeferredDestroyKind::AccelerationStructure:
            m_device.destroyAccelerationStructureKHR(FromDeferredDestroyHandle<vk::AccelerationStructureKHR>(handle));
            break;
        case DeferredDestroyKind::Memory:
            m_device.freeMemory(FromDeferredDestroyHandle<vk::DeviceMemory>(handle));
            break;
        }
    }

    void VulkanDevice::BeginDeferredDestroyTracking(uint64_t nextSubmissionSerial)
    {
        Thread::ScopedLock lock(m_deferredDestroyMutex);
        ++m_deferredDestroyTrackerCount;
        m_deferredDestroyNextSerial = nextSubmissionSerial;
    }

    void VulkanDevice::EndDeferredDestroyTracking()
    {
        {
            Thread::ScopedLock lock(m_deferredDestroyMutex);
            if (m_deferredDestroyTrackerCount > 0)
            {
                --m_deferredDestroyTrackerCount;
            }
            m_bDeferredDestroyFrameRecording = false;
        }
        // 呼び出し元が WaitIdle を済ませているので、列のハンドルは GPU が使っていない
        DrainDeferredDestroyQueue("SwapChainDestroy");
    }

    void VulkanDevice::NotifyDeferredDestroySubmitted(uint64_t submittedSerial)
    {
        Thread::ScopedLock lock(m_deferredDestroyMutex);
        if (submittedSerial + 1 > m_deferredDestroyNextSerial)
        {
            m_deferredDestroyNextSerial = submittedSerial + 1;
        }
        m_bDeferredDestroyFrameRecording = false;
    }

    void VulkanDevice::NotifyDeferredDestroyFrameRecordingBegan()
    {
        Thread::ScopedLock lock(m_deferredDestroyMutex);
        m_bDeferredDestroyFrameRecording = true;
    }

    void VulkanDevice::NotifyDeferredDestroyFrameRecordingAborted()
    {
        Thread::ScopedLock lock(m_deferredDestroyMutex);
        m_bDeferredDestroyFrameRecording = false;
    }

    void VulkanDevice::TakeCompletedDeferredDestroyEntriesLocked(
        uint64_t lastCompletedSerial,
        VariableArray<DeferredDestroyEntry> &outEntries) noexcept
    {
        if (m_deferredDestroyQueue.empty())
        {
            return;
        }
        VariableArray<DeferredDestroyEntry> remaining;
        const size_t takenBefore = outEntries.size();
        for (const DeferredDestroyEntry &entry : m_deferredDestroyQueue)
        {
            if (entry.Serial <= lastCompletedSerial)
            {
                outEntries.push_back(entry);
                m_deferredDestroyPendingMemoryBytes -= entry.MemoryBytes;
            }
            else
            {
                remaining.push_back(entry);
            }
        }
        m_deferredDestroyQueue = std::move(remaining);
        m_deferredDestroyDestroyedCount += outEntries.size() - takenBefore;
    }

    void VulkanDevice::NotifyDeferredDestroyCompleted(uint64_t completedSerial)
    {
        VariableArray<DeferredDestroyEntry> completed;
        bool bLogStats = false;
        {
            Thread::ScopedLock lock(m_deferredDestroyMutex);
            TakeCompletedDeferredDestroyEntriesLocked(completedSerial, completed);
            ++m_deferredDestroyCompletionCount;
            bLogStats = (m_deferredDestroyCompletionCount % kDeferredDestroyStatsLogInterval) == 0;
        }
        for (const DeferredDestroyEntry &entry : completed)
        {
            DestroyDeferredHandle(entry.Kind, entry.Handle);
        }
        if (bLogStats)
        {
            LogDeferredDestroyStats("Periodic");
        }
    }

    void VulkanDevice::DrainDeferredDestroyQueue(const char *reason) noexcept
    {
        VariableArray<DeferredDestroyEntry> drained;
        {
            Thread::ScopedLock lock(m_deferredDestroyMutex);
            drained = std::move(m_deferredDestroyQueue);
            m_deferredDestroyQueue.clear();
            m_deferredDestroyDestroyedCount += drained.size();
            m_deferredDestroyPendingMemoryBytes = 0;
        }
        if (m_device)
        {
            for (const DeferredDestroyEntry &entry : drained)
            {
                DestroyDeferredHandle(entry.Kind, entry.Handle);
            }
        }
        if (reason)
        {
            LogDeferredDestroyStats(reason);
        }
    }

    VulkanDevice::DeferredDestroyStats VulkanDevice::GetDeferredDestroyStats() const
    {
        Thread::ScopedLock lock(m_deferredDestroyMutex);
        DeferredDestroyStats stats;
        stats.Enqueued = m_deferredDestroyEnqueuedCount;
        stats.Destroyed = m_deferredDestroyDestroyedCount;
        stats.Pending = m_deferredDestroyQueue.size();
        stats.Immediate = m_deferredDestroyImmediateCount;
        stats.PendingMemoryBytes = m_deferredDestroyPendingMemoryBytes;
        stats.MaxPendingMemoryBytes = m_deferredDestroyMaxPendingMemoryBytes;
        return stats;
    }

    void VulkanDevice::LogDeferredDestroyStats(const char *reason) const
    {
#if NORVES_ENABLE_STATS
        const DeferredDestroyStats stats = GetDeferredDestroyStats();
        NORVES_LOG_INFO("VulkanDevice",
                        "RHI.DeferredDestroy reason=%s RHI.DeferredDestroy.Enqueued=%llu "
                        "RHI.DeferredDestroy.Destroyed=%llu RHI.DeferredDestroy.Pending=%llu "
                        "RHI.DeferredDestroy.Immediate=%llu RHI.DeferredDestroy.PendingMemoryBytes=%llu "
                        "RHI.DeferredDestroy.MaxPendingMemoryBytes=%llu",
                        reason ? reason : "-",
                        static_cast<unsigned long long>(stats.Enqueued),
                        static_cast<unsigned long long>(stats.Destroyed),
                        static_cast<unsigned long long>(stats.Pending),
                        static_cast<unsigned long long>(stats.Immediate),
                        static_cast<unsigned long long>(stats.PendingMemoryBytes),
                        static_cast<unsigned long long>(stats.MaxPendingMemoryBytes));
#else
        (void)reason;
#endif
    }

    bool VulkanDevice::IsDeviceLost() const
    {
        return m_bDeviceLost.Load();
    }

    bool VulkanDevice::TryGetFatalResultKind(RHI::DeviceLostKind& outKind) const
    {
        const uint8_t kind = m_firstFatalResultKind.Load();
        if (kind == NoFatalResultKind)
        {
            return false;
        }
        outKind = static_cast<RHI::DeviceLostKind>(kind);
        return true;
    }

    void VulkanDevice::RecordFatalResultKind(RHI::DeviceLostKind kind) noexcept
    {
        uint8_t expected = NoFatalResultKind;
        m_firstFatalResultKind.CompareExchangeStrong(expected, static_cast<uint8_t>(kind));
    }

    void VulkanDevice::MarkDeviceLost(RHI::DeviceLostKind kind) noexcept
    {
        if (kind != RHI::DeviceLostKind::DeviceLost && kind != RHI::DeviceLostKind::SurfaceLost)
        {
            return;
        }
        RecordFatalResultKind(kind);
        if (!m_bDeviceLost.Exchange(true))
        {
            try
            {
                NORVES_LOG_ERROR("Vulkan", "DEVICE_LOST kind=%s", RHI::ToString(kind));
            }
            catch (...)
            {
                // ログの確保に失敗しても喪失の記録は残す。
            }
        }
    }

    void VulkanDevice::ThrowIfFatalResult(vk::Result result, const char* message)
    {
        RHI::DeviceLostKind kind{};
        if (!Detail::TryClassifyDeviceLost(result, kind))
        {
            return;
        }
        if (kind == RHI::DeviceLostKind::DeviceLost)
        {
            ReportDeviceFaultOnce();
        }
        else if (kind == RHI::DeviceLostKind::SurfaceLost)
        {
            MarkDeviceLost(kind);
        }
        else
        {
            RecordFatalResultKind(kind);
        }
        throw RHI::DeviceLostError(kind, message);
    }

    bool VulkanDevice::ConsumeForcedDeviceLost(ForcedDeviceLostPoint point) noexcept
    {
#if NORVES_BUILD_DEVELOPMENT
        return point != ForcedDeviceLostPoint::None &&
               m_forcedDeviceLostPoint.CompareExchangeStrong(point, ForcedDeviceLostPoint::None);
#else
        (void)point;
        return false;
#endif
    }

#if NORVES_BUILD_DEVELOPMENT
    void VulkanDevice::ThrowForcedDeviceLost(const char* message)
    {
        MarkDeviceLost(RHI::DeviceLostKind::DeviceLost);
        throw RHI::DeviceLostError(RHI::DeviceLostKind::DeviceLost, message);
    }
#endif

    void VulkanDevice::ReportDeviceFaultOnce() noexcept
    try
    {
        MarkDeviceLost(RHI::DeviceLostKind::DeviceLost);
        if (m_bDeviceFaultReported.Exchange(true))
        {
            return;
        }

        if (m_deviceFaultFeatures.deviceFault != VK_TRUE)
        {
            NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT unavailable feature_device_fault=0");
            return;
        }

        const PFN_vkGetDeviceFaultInfoEXT getDeviceFaultInfo =
            VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceFaultInfoEXT;
        if (getDeviceFaultInfo == nullptr)
        {
            NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT unavailable function_pointer=0");
            return;
        }

        VkDeviceFaultCountsEXT totalCounts{
            VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT,
            nullptr,
            0,
            0,
            0};
        const VkResult totalResult = getDeviceFaultInfo(static_cast<VkDevice>(m_device), &totalCounts, nullptr);
        if (totalResult != VK_SUCCESS && totalResult != VK_INCOMPLETE)
        {
            NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT failed step=counts result=%d", static_cast<int32_t>(totalResult));
            return;
        }

        const uint32_t totalAddressInfoCount = totalCounts.addressInfoCount;
        const uint32_t totalVendorInfoCount = totalCounts.vendorInfoCount;
        const VkDeviceSize totalVendorBinarySize = totalCounts.vendorBinarySize;
        constexpr uint32_t maxCapturedFaultInfos = 16;
        const uint32_t requestedAddressInfoCount = std::min(totalAddressInfoCount, maxCapturedFaultInfos);
        const uint32_t requestedVendorInfoCount = std::min(totalVendorInfoCount, maxCapturedFaultInfos);

        FixedArray<VkDeviceFaultAddressInfoEXT, 16> addressInfos{};
        FixedArray<VkDeviceFaultVendorInfoEXT, 16> vendorInfos{};
        VkDeviceFaultCountsEXT writtenCounts{
            VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT,
            nullptr,
            requestedAddressInfoCount,
            requestedVendorInfoCount,
            0};
        writtenCounts.vendorBinarySize = 0;
        VkDeviceFaultInfoEXT faultInfo{
            VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT,
            nullptr,
            {},
            addressInfos.data(),
            vendorInfos.data(),
            nullptr};
        faultInfo.pVendorBinaryData = nullptr;
        const VkResult detailsResult = getDeviceFaultInfo(static_cast<VkDevice>(m_device), &writtenCounts, &faultInfo);
        if (detailsResult != VK_SUCCESS && detailsResult != VK_INCOMPLETE)
        {
            NORVES_LOG_ERROR("Vulkan", "vkGetDeviceFaultInfoEXT failed step=details result=%d", static_cast<int32_t>(detailsResult));
            return;
        }

        const uint32_t writtenAddressInfoCount = std::min(writtenCounts.addressInfoCount, maxCapturedFaultInfos);
        const uint32_t writtenVendorInfoCount = std::min(writtenCounts.vendorInfoCount, maxCapturedFaultInfos);
        NORVES_LOG_ERROR(
            "Vulkan",
            "vkGetDeviceFaultInfoEXT captured result=%d total_addresses=%u written_addresses=%u total_vendors=%u written_vendors=%u total_vendor_binary_size=%llu written_vendor_binary_size=%llu description=%s",
            static_cast<int32_t>(detailsResult),
            totalAddressInfoCount,
            writtenAddressInfoCount,
            totalVendorInfoCount,
            writtenVendorInfoCount,
            static_cast<unsigned long long>(totalVendorBinarySize),
            static_cast<unsigned long long>(writtenCounts.vendorBinarySize),
            faultInfo.description);

        for (uint32_t index = 0; index < writtenAddressInfoCount; ++index)
        {
            const VkDeviceFaultAddressInfoEXT &addressInfo = addressInfos[index];
            NORVES_LOG_ERROR(
                "Vulkan",
                "vkGetDeviceFaultInfoEXT address index=%u type=%d reported_address=%llu precision=%llu",
                index,
                static_cast<int32_t>(addressInfo.addressType),
                static_cast<unsigned long long>(addressInfo.reportedAddress),
                static_cast<unsigned long long>(addressInfo.addressPrecision));
        }

        for (uint32_t index = 0; index < writtenVendorInfoCount; ++index)
        {
            const VkDeviceFaultVendorInfoEXT &vendorInfo = vendorInfos[index];
            NORVES_LOG_ERROR(
                "Vulkan",
                "vkGetDeviceFaultInfoEXT vendor index=%u description=%s code=%llu data=%llu",
                index,
                vendorInfo.description,
                static_cast<unsigned long long>(vendorInfo.vendorFaultCode),
                static_cast<unsigned long long>(vendorInfo.vendorFaultData));
        }
    }

    catch (...)
    {
        // 診断ログの失敗が待機や後始末に影響しないようにする。
    }

    IGPUResourceAllocator* VulkanDevice::GetResourceAllocator()
    {
        return m_ResourceAllocator.get();
    }

    ShaderCompilerPtr VulkanDevice::CreateShaderCompiler()
    {
        auto compiler = MakeShared<VulkanShaderCompiler>();
        // sparse の常駐を問い合わせる材質シェーダーは、デバイスが shaderResourceResidency を有効にしたときだけ使う。
        compiler->SetSparseResidencyShadingEnabled(m_enabledDeviceFeatures.shaderResourceResidency == VK_TRUE);
        // VT の要求を書く材質シェーダーは、descriptor に要求のバッファを束ねられるデバイス（SupportsVirtualTextureFeedback）だけ使う。
        compiler->SetVirtualTextureFeedbackEnabled(m_Capabilities.SupportsVirtualTextureFeedback());
        // 太陽の VSM の照明の統計は、VT（sparse）とは独立に、断片シェーダーの storage の書き込みが使えるデバイスで数える。
        compiler->SetVsmLightingStatsEnabled(m_Capabilities.SupportsVsmLightingStats());
        return StaticPointerCast<IShaderCompiler>(compiler);
    }

    ShaderCompilerPtr VulkanDevice::CreateSlangShaderCompiler()
    {
        auto compiler = MakeShared<VulkanSlangCompiler>();
        // Slang SDK を組み込んでいないビルドでは、.slang を読む側（ShaderManager）が失敗を出し続けないよう nullptr を返す。
        if (!compiler->IsAvailable())
        {
            return nullptr;
        }
        return StaticPointerCast<IShaderCompiler>(compiler);
    }

    Math::Matrix4x4 VulkanDevice::AdjustProjectionForClipSpace(
        const Math::Matrix4x4 &projection, bool bApplyYFlip) const
    {
        // Vulkanクリップ空間補正行列を構築
        // 右手系座標のZ軸反転（視線方向が-Zのため）+ オプションのY軸反転
        const Math::Matrix4x4 correction =
            Math::MatrixUtils::CreateScale(Math::Vector3(1.0f, bApplyYFlip ? -1.0f : 1.0f, -1.0f));
        return projection * correction;
    }

    // デバイス能力の検出
    void VulkanDevice::DetectCapabilities()
    {
        // 基本情報
        auto props = m_physicalDevice.getProperties();
        std::memcpy(m_Capabilities.DeviceName, props.deviceName.data(),
                    std::min(sizeof(m_Capabilities.DeviceName) - 1, sizeof(props.deviceName)));
        m_Capabilities.bIsNvidia = (props.vendorID == 0x10DE);
        m_Capabilities.bIsDiscreteGPU = (props.deviceType == vk::PhysicalDeviceType::eDiscreteGpu);

        // 撮影ログから、画面微分や LOD の挙動に影響するドライバの版を特定できるようにする。
        [[maybe_unused]] char driverText[48] = {};
        FormatDriverVersion(props.vendorID, props.driverVersion, driverText, sizeof(driverText));
        if (props.vendorID == 0x10DE)
        {
            NORVES_LOG_INFO("VulkanDevice", "GPU_DRIVER name=%s vendor=nvidia version=%s raw=0x%08x",
                            props.deviceName.data(), driverText, props.driverVersion);
        }
        else
        {
            NORVES_LOG_INFO("VulkanDevice", "GPU_DRIVER name=%s vendor=0x%04x version=%s raw=0x%08x",
                            props.deviceName.data(), static_cast<unsigned>(props.vendorID), driverText, props.driverVersion);
        }

        [[maybe_unused]] const uint64_t deviceLocalHeapBytes = SumDeviceLocalHeapBytes(m_memoryProperties);
        NORVES_LOG_INFO("VulkanDevice", "GPU_SELECTED index=%d name=\"%s\" type=%s vram_mib=%llu driver=%s",
                        m_selectedPhysicalDeviceIndex, props.deviceName.data(),
                        RHI::Detail::ToString(ToPhysicalDeviceKind(props.deviceType)),
                        static_cast<unsigned long long>(deviceLocalHeapBytes / (1024ull * 1024ull)), driverText);

#if NORVES_ENABLE_LOGGING
        if (m_capabilityOverrides.HasAny())
        {
            NORVES_LOG_WARNING("VulkanDevice",
                               "CAPABILITY_OVERRIDES no_rt=%d no_neural=%d no_mega_geometry=%d vram_budget_mib=%u 起動引数で GPU の能力を絞っています",
                               static_cast<int>(m_capabilityOverrides.bDisableRayTracing),
                               static_cast<int>(m_capabilityOverrides.bDisableCooperativeVector),
                               static_cast<int>(m_capabilityOverrides.bDisableMegaGeometry),
                               m_capabilityOverrides.VramBudgetMiB);
        }
#endif

        // ========================================
        // Neural Shaders (Cooperative Vector)
        // ========================================
        if (m_optionalFeatureAvailability.bCooperativeVectorExtension)
        {
            // Features2チェーンで実際のサポート状況を問い合わせ
            vk::PhysicalDeviceCooperativeVectorFeaturesNV coopFeatures{};
            vk::PhysicalDeviceFeatures2 features2Query{};
            features2Query.pNext = &coopFeatures;
            m_physicalDevice.getFeatures2(&features2Query);

            m_Capabilities.NeuralShaders.bSupported = (coopFeatures.cooperativeVector == VK_TRUE);
            m_Capabilities.NeuralShaders.bCooperativeVectorTraining = (coopFeatures.cooperativeVectorTraining == VK_TRUE);
            m_Capabilities.NeuralShaders.bCooperativeVectorShaderConvert = m_Capabilities.NeuralShaders.bSupported;

            // プロパティの取得
            vk::PhysicalDeviceCooperativeVectorPropertiesNV coopProps{};
            vk::PhysicalDeviceProperties2 props2{};
            props2.pNext = &coopProps;
            m_physicalDevice.getProperties2(&props2);

            m_Capabilities.NeuralShaders.MaxCooperativeVectorComponents =
                coopProps.maxCooperativeVectorComponents;

            if (m_Capabilities.NeuralShaders.bSupported)
            {
                NORVES_LOG_INFO("VulkanDevice", "Cooperative Vector (Neural Shaders) supported: maxComponents=%u",
                                m_Capabilities.NeuralShaders.MaxCooperativeVectorComponents);
            }
        }

        // ========================================
        // Mega Geometry (Cluster Acceleration Structure) - 検出のみ
        // ========================================
        m_Capabilities.MegaGeometry.bAccelerationStructureSupported =
            m_optionalFeatureAvailability.RayTracing.bAccelerationStructureExtension;
        m_Capabilities.MegaGeometry.bRayTracingPipelineSupported =
            m_optionalFeatureAvailability.RayTracing.bRayTracingPipelineExtension;
        m_Capabilities.MegaGeometry.bSupported =
            m_optionalFeatureAvailability.bClusterAccelerationStructureExtension &&
            m_Capabilities.MegaGeometry.bAccelerationStructureSupported;

        m_Capabilities.RayTracing.bAccelerationStructure =
            m_accelerationStructureFeatures.accelerationStructure == VK_TRUE;
        m_Capabilities.RayTracing.bRayQuery = m_rayQueryFeatures.rayQuery == VK_TRUE;
        m_Capabilities.RayTracing.bRayTracingPipeline =
            m_rayTracingPipelineFeatures.rayTracingPipeline == VK_TRUE;

        DescriptorUpdateAfterBindCapabilities &updateAfterBind = m_Capabilities.DescriptorUpdateAfterBind;
        updateAfterBind.bSupported =
            m_vulkan12Features.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
            m_vulkan12Features.descriptorBindingPartiallyBound == VK_TRUE;
        if (updateAfterBind.bSupported)
        {
            vk::PhysicalDeviceVulkan12Properties vulkan12Props{};
            vk::PhysicalDeviceProperties2 props2{};
            props2.pNext = &vulkan12Props;
            m_physicalDevice.getProperties2(&props2);

            updateAfterBind.MaxPerStageSamplers = vulkan12Props.maxPerStageDescriptorUpdateAfterBindSamplers;
            updateAfterBind.MaxPerStageSampledImages = vulkan12Props.maxPerStageDescriptorUpdateAfterBindSampledImages;
            updateAfterBind.MaxPerStageResources = vulkan12Props.maxPerStageUpdateAfterBindResources;
            updateAfterBind.MaxSetSamplers = vulkan12Props.maxDescriptorSetUpdateAfterBindSamplers;
            updateAfterBind.MaxSetSampledImages = vulkan12Props.maxDescriptorSetUpdateAfterBindSampledImages;
        }
        NORVES_LOG_INFO("VulkanDevice", "DEVICE_CAPS descriptor_uab supported=%d stage_sampled=%u set_sampled=%u",
                        updateAfterBind.bSupported ? 1 : 0,
                        updateAfterBind.MaxPerStageSampledImages,
                        updateAfterBind.MaxSetSampledImages);

        // ========================================
        // Draw Indirect (論理デバイスで有効化済みのコア機能)
        // ========================================
        {
            m_Capabilities.bDrawIndirectCount = (m_vulkan12Features.drawIndirectCount == VK_TRUE);
            m_Capabilities.bBufferDeviceAddress =
                m_vulkan12Features.bufferDeviceAddress == VK_TRUE;
            m_Capabilities.bShaderInt64 =
                m_enabledDeviceFeatures.shaderInt64 == VK_TRUE;
            m_Capabilities.bShaderBufferInt64Atomics =
                m_vulkan12Features.shaderBufferInt64Atomics == VK_TRUE;
            m_Capabilities.bShaderSharedInt64Atomics =
                m_vulkan12Features.shaderSharedInt64Atomics == VK_TRUE;
            NORVES_LOG_INFO("VulkanDevice", "DEVICE_CAPS int64_atomics buffer=%d shared=%d",
                            m_Capabilities.bShaderBufferInt64Atomics ? 1 : 0,
                            m_Capabilities.bShaderSharedInt64Atomics ? 1 : 0);
            m_Capabilities.bSampledImageArrayNonUniformIndexing =
                m_vulkan12Features.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
            m_Capabilities.bDrawIndirectFirstInstance =
                (m_enabledDeviceFeatures.drawIndirectFirstInstance == VK_TRUE);
            m_Capabilities.bMultiDrawIndirect =
                (m_enabledDeviceFeatures.multiDrawIndirect == VK_TRUE);
            m_Capabilities.MaxDrawIndirectCount = m_deviceProperties.limits.maxDrawIndirectCount;
            m_Capabilities.bTextureCompressionBC =
                (m_enabledDeviceFeatures.textureCompressionBC == VK_TRUE);
            m_Capabilities.bGeometryShader =
                (m_enabledDeviceFeatures.geometryShader == VK_TRUE);
            m_Capabilities.bShaderStorageImageExtendedFormats =
                (m_enabledDeviceFeatures.shaderStorageImageExtendedFormats == VK_TRUE);
            m_Capabilities.bFragmentStoresAndAtomics =
                (m_enabledDeviceFeatures.fragmentStoresAndAtomics == VK_TRUE);
            m_Capabilities.MaxStorageBufferRange = m_deviceProperties.limits.maxStorageBufferRange;
            m_Capabilities.MaxUniformBufferRange = m_deviceProperties.limits.maxUniformBufferRange;
            m_Capabilities.MinUniformBufferOffsetAlignment = m_deviceProperties.limits.minUniformBufferOffsetAlignment;
            m_Capabilities.MinStorageBufferOffsetAlignment = m_deviceProperties.limits.minStorageBufferOffsetAlignment;

            // sparse は論理デバイスで有効にできたものだけを載せる（結び付け用のキューが無ければ全て無効）
            const bool bSparseEnabled =
                m_enabledDeviceFeatures.sparseBinding == VK_TRUE && m_sparseBindingQueue && m_sparseBindTimeline &&
                m_renderTimeline;
            m_Capabilities.Sparse.bSparseBinding = bSparseEnabled;
            m_Capabilities.Sparse.bResidencyImage2D =
                bSparseEnabled && m_enabledDeviceFeatures.sparseResidencyImage2D == VK_TRUE;
            m_Capabilities.Sparse.bResidencyAliased =
                bSparseEnabled && m_enabledDeviceFeatures.sparseResidencyAliased == VK_TRUE;
            m_Capabilities.Sparse.bShaderResourceResidency =
                bSparseEnabled && m_enabledDeviceFeatures.shaderResourceResidency == VK_TRUE;
            m_Capabilities.Sparse.bShaderResourceMinLod =
                bSparseEnabled && m_enabledDeviceFeatures.shaderResourceMinLod == VK_TRUE;
            if (m_Capabilities.Sparse.bResidencyImage2D)
            {
                DetectSparseFormatProperties();
            }

            if (m_Capabilities.bDrawIndirectCount)
            {
                NORVES_LOG_INFO("VulkanDevice", "DrawIndirectCount enabled (Vulkan 1.2 core)");
            }

            if (m_Capabilities.bDrawIndirectFirstInstance)
            {
                NORVES_LOG_INFO("VulkanDevice", "DrawIndirectFirstInstance enabled (Vulkan core)");
            }
        }

        // サマリーログ
        const char *deviceName = m_Capabilities.DeviceName;
        NORVES_LOG_INFO("VulkanDevice", "Device Capabilities: GPU=%s, NVIDIA=%s, "
                                        "NeuralShaders=%s, MegaGeometry=%s, AccelerationStructure=%s, "
                                        "RayQuery=%s, RayTracingPipeline=%s, DrawIndirectCount=%s, DrawIndirectFirstInstance=%s, "
                                        "TextureCompressionBC=%s, SparseBinding=%s, SparseResidencyImage2D=%s, "
                                        "ShaderResourceResidency=%s, ShaderResourceMinLod=%s",
                        deviceName,
                        m_Capabilities.bIsNvidia ? "Yes" : "No",
                        m_Capabilities.NeuralShaders.bSupported ? "Yes" : "No",
                        m_Capabilities.MegaGeometry.bSupported ? "Yes" : "No",
                        m_Capabilities.RayTracing.bAccelerationStructure ? "Yes" : "No",
                        m_Capabilities.RayTracing.bRayQuery ? "Yes" : "No",
                        m_Capabilities.RayTracing.bRayTracingPipeline ? "Yes" : "No",
                        m_Capabilities.bDrawIndirectCount ? "Yes" : "No",
                        m_Capabilities.bDrawIndirectFirstInstance ? "Yes" : "No",
                        m_Capabilities.bTextureCompressionBC ? "Yes" : "No",
                        m_Capabilities.Sparse.bSparseBinding ? "Yes" : "No",
                        m_Capabilities.Sparse.bResidencyImage2D ? "Yes" : "No",
                        m_Capabilities.Sparse.bShaderResourceResidency ? "Yes" : "No",
                        m_Capabilities.Sparse.bShaderResourceMinLod ? "Yes" : "No");
    }

    bool VulkanDevice::FindSparseMemoryType(uint32_t &outMemoryTypeIndex)
    {
        NorvesLib::Thread::ScopedLock lock(m_sparseBindMutex);

        if (m_sparseMemoryTypeBits == 0)
        {
            // 見本の sparse イメージ（BC7。BC が無ければ RGBA8）から、結べるメモリタイプの集合を求める
            vk::ImageCreateInfo imageInfo{};
            imageInfo.flags = vk::ImageCreateFlagBits::eSparseBinding | vk::ImageCreateFlagBits::eSparseResidency;
            imageInfo.imageType = vk::ImageType::e2D;
            imageInfo.format = m_Capabilities.bTextureCompressionBC ? vk::Format::eBc7UnormBlock
                                                                    : vk::Format::eR8G8B8A8Unorm;
            imageInfo.extent = vk::Extent3D{256, 256, 1};
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = vk::SampleCountFlagBits::e1;
            imageInfo.tiling = vk::ImageTiling::eOptimal;
            imageInfo.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
            imageInfo.sharingMode = vk::SharingMode::eExclusive;
            imageInfo.initialLayout = vk::ImageLayout::eUndefined;

            const auto probe = m_device.createImage(imageInfo);
            if (probe.result != vk::Result::eSuccess)
            {
                NORVES_LOG_ERROR("Vulkan", "sparseの塊のメモリタイプを求める見本のイメージを作れません: result=%d",
                                 static_cast<int>(probe.result));
                return false;
            }
            m_sparseMemoryTypeBits = m_device.getImageMemoryRequirements(probe.value).memoryTypeBits;
            m_device.destroyImage(probe.value);
        }

        // DeviceLocal で、あればホストから見えないタイプ（ホストから見えるものは最後の手段）
        int32_t fallback = -1;
        for (uint32_t i = 0; i < m_memoryProperties.memoryTypeCount; ++i)
        {
            if ((m_sparseMemoryTypeBits & (1u << i)) == 0)
            {
                continue;
            }
            const vk::MemoryPropertyFlags flags = m_memoryProperties.memoryTypes[i].propertyFlags;
            if (!(flags & vk::MemoryPropertyFlagBits::eDeviceLocal))
            {
                continue;
            }
            if (!(flags & vk::MemoryPropertyFlagBits::eHostVisible))
            {
                outMemoryTypeIndex = i;
                return true;
            }
            if (fallback < 0)
            {
                fallback = static_cast<int32_t>(i);
            }
        }
        if (fallback >= 0)
        {
            outMemoryTypeIndex = static_cast<uint32_t>(fallback);
            return true;
        }

        NORVES_LOG_ERROR("Vulkan", "sparseの塊を置ける DeviceLocal のメモリタイプがありません: typeBits=0x%x",
                         m_sparseMemoryTypeBits);
        return false;
    }

    SparseMemoryBlockPtr VulkanDevice::CreateSparseMemoryBlock(uint64_t sizeBytes, const char *debugName)
    {
        const char *name = debugName != nullptr ? debugName : "";
        if (!m_Capabilities.Sparse.bSparseBinding || !m_Capabilities.Sparse.bResidencyImage2D)
        {
            NORVES_LOG_ERROR("Vulkan", "sparseの塊を作れません: sparse の結び付けまたは 2D の residency が有効ではありません name=%s",
                             name);
            return nullptr;
        }
        if (sizeBytes == 0 || sizeBytes % SparsePageSizeBytes != 0)
        {
            NORVES_LOG_ERROR("Vulkan", "sparseの塊の大きさは 64 KiB の倍数でなければなりません: size=%llu name=%s",
                             static_cast<unsigned long long>(sizeBytes), name);
            return nullptr;
        }

        uint32_t memoryTypeIndex = 0;
        if (!FindSparseMemoryType(memoryTypeIndex))
        {
            return nullptr;
        }

        vk::MemoryAllocateInfo allocInfo{};
        allocInfo.allocationSize = sizeBytes;
        allocInfo.memoryTypeIndex = memoryTypeIndex;
        const auto allocResult = m_device.allocateMemory(allocInfo);
        if (allocResult.result != vk::Result::eSuccess)
        {
            NORVES_LOG_ERROR("Vulkan", "sparseの塊のメモリを確保できません: result=%d size=%llu name=%s",
                             static_cast<int>(allocResult.result), static_cast<unsigned long long>(sizeBytes), name);
            return nullptr;
        }

        SetDebugObjectName(vk::ObjectType::eDeviceMemory,
                           reinterpret_cast<uint64_t>(static_cast<VkDeviceMemory>(allocResult.value)), debugName);
        return StaticPointerCast<ISparseMemoryBlock>(MakeShared<VulkanSparseMemoryBlock>(
            m_device, allocResult.value, sizeBytes, memoryTypeIndex, static_cast<const void *>(this)));
    }

    VulkanDevice::GraphicsSubmitScope::GraphicsSubmitScope(VulkanDevice &device) : m_owner(device)
    {
        m_owner.m_sparseBindMutex.Lock();
        m_bLocked = true;
    }

    VulkanDevice::GraphicsSubmitScope::~GraphicsSubmitScope()
    {
        if (!m_bLocked)
        {
            return;
        }
        // 割り当てた値が確定していない（提出が失敗した）ので、値を戻す。ロックの下なので、
        // 他の提出や結び付けが、戻す前の値を見ることはない。
        if (m_bAcquired)
        {
            m_owner.m_renderSubmittedValue = m_previousRenderValue;
        }
        m_owner.m_sparseBindMutex.Unlock();
    }

    bool VulkanDevice::GraphicsSubmitScope::GetSparseBindWait(vk::Semaphore &outSemaphore, uint64_t &outValue) const
    {
        if (m_owner.m_sparseBindSubmittedValue == 0)
        {
            return false;
        }
        outSemaphore = m_owner.m_sparseBindTimeline;
        outValue = m_owner.m_sparseBindSubmittedValue;
        return true;
    }

    bool VulkanDevice::GraphicsSubmitScope::AcquireRenderSignal(vk::Semaphore &outSemaphore, uint64_t &outValue)
    {
        if (!m_owner.m_renderTimeline)
        {
            return false;
        }
        if (!m_bAcquired)
        {
            m_previousRenderValue = m_owner.m_renderSubmittedValue;
            m_owner.m_renderSubmittedValue = m_previousRenderValue + 1;
            m_bAcquired = true;
        }
        outSemaphore = m_owner.m_renderTimeline;
        outValue = m_owner.m_renderSubmittedValue;
        return true;
    }

    void VulkanDevice::GraphicsSubmitScope::Commit()
    {
        m_bAcquired = false;
        if (m_bLocked)
        {
            m_bLocked = false;
            m_owner.m_sparseBindMutex.Unlock();
        }
    }

    bool VulkanDevice::BindSparse(const SparseBindRequest &request)
    {
        if (request.IsEmpty())
        {
            return true;
        }
        if (!m_sparseBindingQueue || !m_sparseBindTimeline || !m_renderTimeline)
        {
            NORVES_LOG_ERROR("Vulkan", "sparseの結び付けを出せません: sparseBinding が有効ではありません");
            return false;
        }

        // 要求をテクスチャごとにまとめる（全部の検証が通ってから提出するので、途中で失敗しても何も変わらない）
        struct TextureBinds
        {
            VulkanTexture *Texture = nullptr;
            VariableArray<vk::SparseImageMemoryBind> ImageBinds;
            VariableArray<vk::SparseMemoryBind> OpaqueBinds;
        };
        VariableArray<TextureBinds> groups;

        auto findGroup = [&groups](ITexture *texture) -> TextureBinds *
        {
            VulkanTexture *vkTexture = dynamic_cast<VulkanTexture *>(texture);
            if (vkTexture == nullptr || !vkTexture->IsSparse())
            {
                return nullptr;
            }
            for (TextureBinds &group : groups)
            {
                if (group.Texture == vkTexture)
                {
                    return &group;
                }
            }
            TextureBinds added;
            added.Texture = vkTexture;
            groups.push_back(std::move(added));
            return &groups.back();
        };

        // 結ぶページが、このデバイスの塊の中にあり、テクスチャの要件（整列・メモリタイプ）を満たすか
        auto validatePage = [this](const VulkanTexture &texture, const SparsePageRef &page) -> VulkanSparseMemoryBlock *
        {
            VulkanSparseMemoryBlock *block = dynamic_cast<VulkanSparseMemoryBlock *>(page.Block);
            if (block == nullptr || block->GetOwner() != static_cast<const void *>(this))
            {
                NORVES_LOG_ERROR("Vulkan", "sparseの結び付けに、このデバイスの塊ではないページが指定されました");
                return nullptr;
            }
            const uint64_t alignment = texture.GetSparseMemoryAlignment();
            // 加算するとオーバーフローで範囲内に見えるので、塊の大きさからの引き算で範囲を確かめる
            if (page.OffsetBytes % SparsePageSizeBytes != 0 || block->GetSizeBytes() < SparsePageSizeBytes ||
                page.OffsetBytes > block->GetSizeBytes() - SparsePageSizeBytes ||
                alignment == 0 || page.OffsetBytes % alignment != 0)
            {
                NORVES_LOG_ERROR("Vulkan",
                                 "sparseのページの位置が不正です: offset=%llu blockSize=%llu alignment=%llu",
                                 static_cast<unsigned long long>(page.OffsetBytes),
                                 static_cast<unsigned long long>(block->GetSizeBytes()),
                                 static_cast<unsigned long long>(alignment));
                return nullptr;
            }
            if ((texture.GetSparseMemoryTypeBits() & (1u << block->GetMemoryTypeIndex())) == 0)
            {
                NORVES_LOG_ERROR("Vulkan",
                                 "sparseの塊のメモリタイプがテクスチャの要件に合いません: memoryType=%u typeBits=0x%x",
                                 block->GetMemoryTypeIndex(), texture.GetSparseMemoryTypeBits());
                return nullptr;
            }
            return block;
        };

        for (const SparseTileBind &bind : request.Tiles)
        {
            TextureBinds *group = findGroup(bind.Texture);
            if (group == nullptr)
            {
                NORVES_LOG_ERROR("Vulkan", "sparseの結び付けの対象が sparse テクスチャではありません");
                return false;
            }
            VulkanTexture &texture = *group->Texture;
            const SparseTextureInfo &info = texture.GetSparseInfoRef();
            if (!texture.IsValidSparseTile(bind.MipLevel, bind.TileX, bind.TileY) ||
                info.TileSizeBytes != SparsePageSizeBytes)
            {
                NORVES_LOG_ERROR("Vulkan",
                                 "sparseのタイルが範囲外です: mip=%u x=%u y=%u tailFirst=%u tileBytes=%u",
                                 bind.MipLevel, bind.TileX, bind.TileY, info.MipTailFirstLevel, info.TileSizeBytes);
                return false;
            }

            const uint32_t mipWidth = std::max(1u, texture.GetWidth() >> bind.MipLevel);
            const uint32_t mipHeight = std::max(1u, texture.GetHeight() >> bind.MipLevel);
            const uint32_t offsetX = bind.TileX * info.TileWidth;
            const uint32_t offsetY = bind.TileY * info.TileHeight;

            vk::SparseImageMemoryBind imageBind{};
            imageBind.subresource.aspectMask = vk::ImageAspectFlagBits::eColor;
            imageBind.subresource.mipLevel = bind.MipLevel;
            imageBind.subresource.arrayLayer = 0;
            imageBind.offset = vk::Offset3D{static_cast<int32_t>(offsetX), static_cast<int32_t>(offsetY), 0};
            imageBind.extent = vk::Extent3D{std::min(info.TileWidth, mipWidth - offsetX),
                                            std::min(info.TileHeight, mipHeight - offsetY), 1};
            if (bind.Page.IsValid())
            {
                VulkanSparseMemoryBlock *block = validatePage(texture, bind.Page);
                if (block == nullptr)
                {
                    return false;
                }
                imageBind.memory = block->GetMemory();
                imageBind.memoryOffset = bind.Page.OffsetBytes;
            }
            group->ImageBinds.push_back(imageBind);
        }

        for (const SparseMipTailBind &bind : request.MipTails)
        {
            TextureBinds *group = findGroup(bind.Texture);
            if (group == nullptr)
            {
                NORVES_LOG_ERROR("Vulkan", "sparseの結び付けの対象が sparse テクスチャではありません");
                return false;
            }
            VulkanTexture &texture = *group->Texture;
            const SparseTextureInfo &info = texture.GetSparseInfoRef();
            if (bind.PageIndex >= texture.GetSparseMipTailPageCount())
            {
                NORVES_LOG_ERROR("Vulkan", "sparseのミップテイルのページが範囲外です: page=%u pages=%u",
                                 bind.PageIndex, texture.GetSparseMipTailPageCount());
                return false;
            }

            const uint64_t pageOffset = static_cast<uint64_t>(bind.PageIndex) * SparsePageSizeBytes;
            vk::SparseMemoryBind opaqueBind{};
            opaqueBind.resourceOffset = info.MipTailOffset + pageOffset;
            opaqueBind.size = std::min<uint64_t>(SparsePageSizeBytes, info.MipTailSize - pageOffset);
            if (bind.Page.IsValid())
            {
                VulkanSparseMemoryBlock *block = validatePage(texture, bind.Page);
                if (block == nullptr)
                {
                    return false;
                }
                opaqueBind.memory = block->GetMemory();
                opaqueBind.memoryOffset = bind.Page.OffsetBytes;
            }
            group->OpaqueBinds.push_back(opaqueBind);
        }

        VariableArray<vk::SparseImageMemoryBindInfo> imageInfos;
        VariableArray<vk::SparseImageOpaqueMemoryBindInfo> opaqueInfos;
        for (const TextureBinds &group : groups)
        {
            if (!group.ImageBinds.empty())
            {
                vk::SparseImageMemoryBindInfo info{};
                info.image = group.Texture->GetVkImage();
                info.bindCount = static_cast<uint32_t>(group.ImageBinds.size());
                info.pBinds = group.ImageBinds.data();
                imageInfos.push_back(info);
            }
            if (!group.OpaqueBinds.empty())
            {
                vk::SparseImageOpaqueMemoryBindInfo info{};
                info.image = group.Texture->GetVkImage();
                info.bindCount = static_cast<uint32_t>(group.OpaqueBinds.size());
                info.pBinds = group.OpaqueBinds.data();
                opaqueInfos.push_back(info);
            }
        }

        // タイルやミップテイルのページを外す要求は、外すページを読む描画が実行中でも未定義の読み出しにならないよう、
        // それまでに提出した描画の完了を待ってから外す（結ぶだけの要求は何も待たない）。
        bool bUnbind = false;
        for (const SparseTileBind &bind : request.Tiles)
        {
            bUnbind = bUnbind || !bind.Page.IsValid();
        }
        for (const SparseMipTailBind &bind : request.MipTails)
        {
            bUnbind = bUnbind || !bind.Page.IsValid();
        }

        {
            NorvesLib::Thread::ScopedLock lock(m_sparseBindMutex);

            // 前の結び付けの完了を待ち（結び付け同士の順序）、値を1つ進めて通知する。
            // タイムラインなので、描画側がまだ待っていなくても、次の結び付けは重ねて通知できる
            // （描画の提出は、その時点の最新の値を待つ）。
            const uint64_t waitValue = m_sparseBindSubmittedValue;
            const uint64_t signalValue = waitValue + 1;
            // 描画の提出は値の割り当てと提出を同じミューテックスの下で行うので、ここで読む最新の値までの描画は
            // すべて提出済みで、通知されるのを待てる（待つ値が提出されない穴はできない）。
            const uint64_t renderWaitValue = bUnbind ? m_renderSubmittedValue : 0;

            vk::Semaphore waitSemaphores[2];
            uint64_t waitValues[2] = {0, 0};
            uint32_t waitCount = 0;
            if (waitValue > 0)
            {
                waitSemaphores[waitCount] = m_sparseBindTimeline;
                waitValues[waitCount] = waitValue;
                ++waitCount;
            }
            if (renderWaitValue > 0)
            {
                waitSemaphores[waitCount] = m_renderTimeline;
                waitValues[waitCount] = renderWaitValue;
                ++waitCount;
            }

            vk::TimelineSemaphoreSubmitInfo timelineInfo{};
            timelineInfo.waitSemaphoreValueCount = waitCount;
            timelineInfo.pWaitSemaphoreValues = waitCount > 0 ? waitValues : nullptr;
            timelineInfo.signalSemaphoreValueCount = 1;
            timelineInfo.pSignalSemaphoreValues = &signalValue;

            vk::BindSparseInfo bindInfo{};
            bindInfo.pNext = &timelineInfo;
            bindInfo.waitSemaphoreCount = waitCount;
            bindInfo.pWaitSemaphores = waitCount > 0 ? waitSemaphores : nullptr;
            bindInfo.imageOpaqueBindCount = static_cast<uint32_t>(opaqueInfos.size());
            bindInfo.pImageOpaqueBinds = opaqueInfos.empty() ? nullptr : opaqueInfos.data();
            bindInfo.imageBindCount = static_cast<uint32_t>(imageInfos.size());
            bindInfo.pImageBinds = imageInfos.empty() ? nullptr : imageInfos.data();
            bindInfo.signalSemaphoreCount = 1;
            bindInfo.pSignalSemaphores = &m_sparseBindTimeline;

            const vk::Result bindResult = m_sparseBindingQueue.bindSparse(1, &bindInfo, nullptr);
            if (bindResult != vk::Result::eSuccess)
            {
                NORVES_LOG_ERROR("Vulkan", "vkQueueBindSparse に失敗しました: result=%d tiles=%zu tailPages=%zu",
                                 static_cast<int>(bindResult), request.Tiles.size(), request.MipTails.size());
                if (bindResult == vk::Result::eErrorDeviceLost)
                {
                    ReportDeviceFaultOnce();
                }
                return false;
            }
            m_sparseBindSubmittedValue = signalValue;
        }

        // 提出できたので、テクスチャごとの結び付けの状態と結んだ量（台帳）を更新する
        for (const SparseTileBind &bind : request.Tiles)
        {
            static_cast<VulkanTexture *>(bind.Texture)->CommitSparseTileBinding(
                bind.MipLevel, bind.TileX, bind.TileY, bind.Page.IsValid());
        }
        for (const SparseMipTailBind &bind : request.MipTails)
        {
            static_cast<VulkanTexture *>(bind.Texture)->CommitSparseMipTailBinding(bind.PageIndex, bind.Page.IsValid());
        }
        return true;
    }

    bool VulkanDevice::ValidateSparseTextureDesc(const TextureDesc &desc) const
    {
        const char *name = desc.DebugName != nullptr ? desc.DebugName : "";
        const SparseCapabilities &sparse = m_Capabilities.Sparse;

        if (!sparse.bSparseBinding || !sparse.bResidencyImage2D)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: デバイスが sparse の結び付けまたは2Dの部分常駐に対応していません name=%s",
                             name);
            return false;
        }

        // 2D・配列1枚・サンプル数1の色のテクスチャだけが対象（VT の材質のテクスチャ）
        if (desc.Dimension != TextureDimension::Texture2D || desc.IsCubemap || desc.ArraySize != 1 || desc.Depth != 1)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: 2D・配列1枚・キューブでないものだけ作れます name=%s", name);
            return false;
        }

        if ((desc.Usage & ResourceUsage::RenderTarget) != ResourceUsage::None ||
            (desc.Usage & ResourceUsage::DepthStencil) != ResourceUsage::None)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: レンダーターゲット・深度にはできません name=%s", name);
            return false;
        }

        if (desc.MipLevels == 0 || desc.MipLevels > SparseTextureInfo::MaxMipLevels)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: ミップ数 %u は 1〜%u の範囲外です name=%s",
                             desc.MipLevels, SparseTextureInfo::MaxMipLevels, name);
            return false;
        }

        const SparseFormatProperties *format = sparse.FindFormat(desc.TextureFormat);
        if (format == nullptr || !format->bSupported || !format->bStandardBlockShape)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: この形式は標準ブロック形状の sparse に対応していません format=%d name=%s",
                             static_cast<int>(desc.TextureFormat), name);
            return false;
        }

        // 用途によって sparse に対応しない組がある（例: ストレージ用途）ため、
        // 実際に作る usage・flags で形式の対応・標準ブロック形状・大きさの上限を照会する
        const vk::Format vkFormat = ConvertToVkFormat(desc.TextureFormat);
        const vk::ImageUsageFlags usage = ConvertToVkImageUsageFlags(desc.Usage);
        const vk::ImageCreateFlags createFlags =
            vk::ImageCreateFlagBits::eSparseBinding | vk::ImageCreateFlagBits::eSparseResidency;

        // 非対応は異常ではないので、assert する値返し版ではなく Result を返す版で照会する
        vk::ImageFormatProperties limits;
        const vk::Result formatResult = m_physicalDevice.getImageFormatProperties(
            vkFormat, vk::ImageType::e2D, vk::ImageTiling::eOptimal, usage, createFlags, &limits);
        if (formatResult != vk::Result::eSuccess)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: この形式と用途の組は sparse に対応していません "
                             "format=%d usage=0x%x name=%s",
                             static_cast<int>(desc.TextureFormat), static_cast<uint32_t>(usage), name);
            return false;
        }
        if (desc.Width > limits.maxExtent.width || desc.Height > limits.maxExtent.height ||
            desc.MipLevels > limits.maxMipLevels)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: 大きさかミップ数が上限を超えています "
                             "size=%ux%u mips=%u 上限=%ux%u/%u name=%s",
                             desc.Width, desc.Height, desc.MipLevels, limits.maxExtent.width,
                             limits.maxExtent.height, limits.maxMipLevels, name);
            return false;
        }

        bool bStandardColor = false;
        const auto sparseProperties = m_physicalDevice.getSparseImageFormatProperties(
            vkFormat, vk::ImageType::e2D, vk::SampleCountFlagBits::e1, usage, vk::ImageTiling::eOptimal);
        for (const auto &property : sparseProperties)
        {
            if ((property.aspectMask & vk::ImageAspectFlagBits::eColor) &&
                !(property.flags & vk::SparseImageFormatFlagBits::eNonstandardBlockSize))
            {
                bStandardColor = true;
                break;
            }
        }
        if (!bStandardColor)
        {
            NORVES_LOG_ERROR("Vulkan",
                             "sparseテクスチャを作れません: この用途では標準ブロック形状の sparse になりません "
                             "format=%d usage=0x%x name=%s",
                             static_cast<int>(desc.TextureFormat), static_cast<uint32_t>(usage), name);
            return false;
        }

        return true;
    }

    // 形式ごとの sparse 2D テクスチャの標準ブロック形状を照会する
    void VulkanDevice::DetectSparseFormatProperties()
    {
        // VT の対象になる形式（BC 圧縮と、高さマップ等の R16、非圧縮の予備）
        const Format sparseFormats[] = {
            Format::BC1_UNORM, Format::BC1_SRGB, Format::BC4_UNORM, Format::BC5_UNORM,
            Format::BC7_UNORM, Format::BC7_SRGB, Format::R16_UNORM, Format::R16_FLOAT,
            Format::R8G8B8A8_UNORM};

        SparseCapabilities &sparse = m_Capabilities.Sparse;
        sparse.FormatCount = 0;
        for (const Format format : sparseFormats)
        {
            if (sparse.FormatCount >= SparseCapabilities::MaxFormats)
            {
                break;
            }

            SparseFormatProperties &entry = sparse.Formats[sparse.FormatCount];
            entry = SparseFormatProperties{};
            entry.TextureFormat = format;

            const vk::Format vkFormat = ToVkFormat(format);
            if (vkFormat != vk::Format::eUndefined)
            {
                const auto properties = m_physicalDevice.getSparseImageFormatProperties(
                    vkFormat, vk::ImageType::e2D, vk::SampleCountFlagBits::e1,
                    vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst,
                    vk::ImageTiling::eOptimal);
                for (const auto &property : properties)
                {
                    if (!(property.aspectMask & vk::ImageAspectFlagBits::eColor))
                    {
                        continue;
                    }
                    entry.bSupported = true;
                    entry.GranularityWidth = property.imageGranularity.width;
                    entry.GranularityHeight = property.imageGranularity.height;
                    entry.bStandardBlockShape =
                        !(property.flags & vk::SparseImageFormatFlagBits::eNonstandardBlockSize);
                    entry.bSingleMipTail =
                        (property.flags & vk::SparseImageFormatFlagBits::eSingleMiptail) ==
                        vk::SparseImageFormatFlagBits::eSingleMiptail;
                    break;
                }
            }

            NORVES_LOG_INFO("VulkanDevice", "Sparse format: format=%d supported=%s granularity=%ux%u standard=%s",
                            static_cast<int32_t>(format), entry.bSupported ? "Yes" : "No",
                            entry.GranularityWidth, entry.GranularityHeight,
                            entry.bStandardBlockShape ? "Yes" : "No");
            ++sparse.FormatCount;
        }
    }

} // namespace NorvesLib::RHI::Vulkan

#include "PackageChunks.h"
#include "Thread/Atomic.h"
#include "Thread/ConditionVariable.h"
#include "Thread/JobSystem.h"
#include "Thread/Mutex.h"
#include "Thread/Task.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <zstd.h>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace AssetPackageZstdFormat;

        uint32_t ReadLe32(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint32_t>(data[offset]) |
                   (static_cast<uint32_t>(data[offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[offset + 2]) << 16) |
                   (static_cast<uint32_t>(data[offset + 3]) << 24);
        }

        uint64_t ReadLe64(const uint8_t* data, size_t offset) noexcept
        {
            return static_cast<uint64_t>(ReadLe32(data, offset)) |
                   (static_cast<uint64_t>(ReadLe32(data, offset + 4)) << 32);
        }

        bool DecompressFrame(const uint8_t* frame, size_t frameSize, size_t chunkSize,
                             size_t skip, size_t copySize, uint8_t* dst)
        {
            if (ZSTD_getFrameContentSize(frame, frameSize) != chunkSize)
            {
                return false;
            }
            const size_t compressedSize = ZSTD_findFrameCompressedSize(frame, frameSize);
            if (ZSTD_isError(compressedSize) || compressedSize != frameSize)
            {
                return false;
            }

            if (copySize == chunkSize)
            {
                return ZSTD_decompress(dst, chunkSize, frame, frameSize) == chunkSize;
            }

            Container::TUniquePtr<uint8_t[]> buffer(new uint8_t[chunkSize]);
            if (ZSTD_decompress(buffer.get(), chunkSize, frame, frameSize) != chunkSize)
            {
                return false;
            }
            std::memcpy(dst, buffer.get() + skip, copySize);
            return true;
        }
    } // namespace

    bool IsValidPackageEntrySize(uint16_t minorVersion, AssetPackageCompression compression,
                                 uint64_t storedSize, uint64_t uncompressedSize) noexcept
    {
        if (uncompressedSize > SIZE_MAX)
        {
            return false;
        }
        if (compression == AssetPackageCompression::None)
        {
            return storedSize == uncompressedSize;
        }
        if (minorVersion != AssetPackageFormatV1::VersionMinorCompressed || compression != AssetPackageCompression::Zstd)
        {
            return false;
        }

        // 表を読まず、最大のチャンクで分けても必要な件数が表に収まるかを調べる。
        using namespace AssetPackageZstdFormat;
        const uint64_t minimumChunkCount = uncompressedSize == 0 ? 0 : 1 + (uncompressedSize - 1) / MaximumChunkSize;
        return minimumChunkCount <= UINT32_MAX &&
               storedSize >= TableHeaderSize + minimumChunkCount * ChunkRecordSize;
    }

    size_t PackageChunkTable::GetRequiredSize(AssetBlob::ByteSpan header,
                                              const AssetPackageEntryLocation& location) noexcept
    {
        if (location.Compression != AssetPackageCompression::Zstd || location.UncompressedSize > SIZE_MAX ||
            header.size() < TableHeaderSize || header.data() == nullptr)
        {
            return 0;
        }

        const uint32_t chunkSize = ReadLe32(header.data(), TableHeaderOffset::ChunkSize);
        const uint32_t count = ReadLe32(header.data(), TableHeaderOffset::ChunkCount);
        if (chunkSize < MinimumChunkSize || chunkSize > MaximumChunkSize || (chunkSize & (chunkSize - 1)) != 0 ||
            ReadLe64(header.data(), TableHeaderOffset::Reserved) != 0)
        {
            return 0;
        }

        const uint64_t size = location.UncompressedSize;
        const uint64_t expectedCount = size == 0 ? 0 : 1 + (size - 1) / chunkSize;
        const uint64_t tableSize = TableHeaderSize + static_cast<uint64_t>(count) * ChunkRecordSize;
        // 各フレームは少なくとも 1 バイトを占める。空のエントリにはヘッダだけがある。
        if (count != expectedCount || tableSize > SIZE_MAX || tableSize > location.StoredSize ||
            location.StoredSize - tableSize < count || (count == 0 && location.StoredSize != tableSize))
        {
            return 0;
        }
        return static_cast<size_t>(tableSize);
    }

    Container::TUniquePtr<PackageChunkTable> PackageChunkTable::Parse(
        AssetBlob::ByteSpan bytes, const AssetPackageEntryLocation& location) noexcept
    {
        const size_t tableSize = GetRequiredSize(bytes, location);
        if (tableSize == 0 || bytes.size() < tableSize)
        {
            return {};
        }

        try
        {
            Container::TUniquePtr<PackageChunkTable> table(new PackageChunkTable());
            table->m_ChunkSize = ReadLe32(bytes.data(), TableHeaderOffset::ChunkSize);
            table->m_UncompressedSize = location.UncompressedSize;
            const size_t count = ReadLe32(bytes.data(), TableHeaderOffset::ChunkCount);
            table->m_Offsets.reserve(count + 1);
            uint64_t next = tableSize;
            table->m_Offsets.push_back(next);
            for (size_t index = 0; index < count; ++index)
            {
                const uint8_t* record = bytes.data() + TableHeaderSize + index * ChunkRecordSize;
                const uint64_t offset = ReadLe64(record, ChunkRecordOffset::CompressedOffset);
                const uint32_t size = ReadLe32(record, ChunkRecordOffset::CompressedSize);
                if (offset != next || size == 0 || size > location.StoredSize - next ||
                    ReadLe32(record, ChunkRecordOffset::Reserved) != 0)
                {
                    return {};
                }
                next += size;
                table->m_Offsets.push_back(next);
            }
            if (next != location.StoredSize)
            {
                return {};
            }
            return table;
        }
        catch (...)
        {
            return {};
        }
    }

    bool PackageChunkTable::GetRange(uint64_t offset, size_t size, Range& out) const noexcept
    {
        if (offset > m_UncompressedSize || size > m_UncompressedSize - offset)
        {
            return false;
        }
        if (size == 0)
        {
            out = {};
            return true;
        }

        const size_t first = static_cast<size_t>(offset / m_ChunkSize);
        const size_t end = static_cast<size_t>((offset + size - 1) / m_ChunkSize) + 1;
        const uint64_t storedSize = m_Offsets[end] - m_Offsets[first];
        if (storedSize > SIZE_MAX)
        {
            return false;
        }
        out = {first, end - first, m_Offsets[first], static_cast<size_t>(storedSize)};
        return true;
    }

    bool PackageChunkTable::Decompress(uint64_t offset, size_t size, AssetBlob::ByteSpan frames,
                                       uint8_t* dst) const noexcept
    {
        Range range;
        if (!GetRange(offset, size, range) || frames.size() != range.StoredSize)
        {
            return false;
        }
        if (size == 0)
        {
            return true;
        }
        if (dst == nullptr || frames.data() == nullptr)
        {
            return false;
        }

        try
        {
            Thread::Atomic<bool> bFailed(false);
            // 最初の読み込みが重なっても、ジョブシステムの初回取得は一度だけ行う。
            static Thread::JobSystem& jobs = Thread::JobSystem::Get();
            const auto decompress = [&]()
            {
                jobs.ParallelFor(range.Count, 1, [&](size_t index)
                {
                    const size_t chunk = range.First + index;
                    const size_t frameStart = static_cast<size_t>(m_Offsets[chunk] - range.StoredOffset);
                    const size_t frameSize = static_cast<size_t>(m_Offsets[chunk + 1] - m_Offsets[chunk]);
                    const uint64_t start = static_cast<uint64_t>(chunk) * m_ChunkSize;
                    const uint64_t end = (std::min)(start + m_ChunkSize, m_UncompressedSize);
                    const uint64_t copyStart = (std::max)(offset, start);
                    const uint64_t copyEnd = (std::min)(offset + size, end);
                    if (!DecompressFrame(frames.data() + frameStart, frameSize, static_cast<size_t>(end - start),
                                         static_cast<size_t>(copyStart - start), static_cast<size_t>(copyEnd - copyStart),
                                         dst + static_cast<size_t>(copyStart - offset)))
                    {
                        bFailed.Store(true);
                    }
                });
            };

            // ワーカーは自身で展開を進める。初期化前でも提出は通るため、稼働中かを先に確かめる。
            if (Thread::JobSystem::IsWorkerThread() || !jobs.IsAcceptingTasks() || jobs.GetWorkerThreadCount() == 0)
            {
                decompress();
                return !bFailed.Load();
            }

            Thread::Mutex startMutex;
            Thread::ConditionVariable started;
            bool bStarted = false;
            const auto task = Thread::Task::Create([&]() noexcept
            {
                try
                {
                    {
                        Thread::ScopedLock lock(startMutex);
                        bStarted = true;
                    }
                    started.NotifyOne();
                    decompress();
                }
                catch (...)
                {
                    // ParallelFor が投げ直した例外もタスクの外に出さない。
                    bFailed.Store(true);
                }
            }, Thread::TaskPriority::HIGH);

            try
            {
                if (jobs.SubmitTask(task))
                {
                    // 常駐タスクや呼び手のロック待ちで全員が塞がる場合に備え、開始だけに期限を設ける。
                    using namespace std::chrono_literals;
                    constexpr auto WorkerStartTimeout = 5ms;
                    bool bTimedOut;
                    {
                        Thread::ScopedLock lock(startMutex);
                        bTimedOut = !started.WaitFor(startMutex, WorkerStartTimeout, [&]() { return bStarted; });
                    }
                    if (bTimedOut)
                    {
                        task->Cancel();
                    }
                }
                // 開始と取り消しが競合しても、スタックを参照する関数が終わるまで待つ。
                task->Wait();
            }
            catch (...)
            {
                // 提出後に待機が失敗しても、スタックを参照するタスクを残さない。
                task->Cancel();
                task->Wait();
                return false;
            }

            // 提出拒否や停止を含め、関数が実行されないと確定したときだけ自分で展開する。
            if (task->IsCanceled())
            {
                decompress();
            }
            return !bFailed.Load();
        }
        catch (...)
        {
            return false;
        }
    }

    AssetBlob DecompressPackageEntry(AssetBlob::ByteSpan stored, const AssetPackageEntryLocation& location) noexcept
    {
        if (stored.size() != location.StoredSize || (!stored.empty() && stored.data() == nullptr) ||
            !IsValidPackageEntrySize(AssetPackageFormatV1::VersionMinorCompressed, location.Compression,
                                     location.StoredSize, location.UncompressedSize))
        {
            return {};
        }

        try
        {
            Container::TUniquePtr<PackageChunkTable> chunks;
            if (location.Compression == AssetPackageCompression::Zstd)
            {
                chunks = PackageChunkTable::Parse(stored, location);
                if (!chunks)
                {
                    return {};
                }
            }

            uint8_t* dst = nullptr;
            const size_t size = static_cast<size_t>(location.UncompressedSize);
            AssetBlob result = AssetBlob::AllocateUninitialized(size, dst);
            if (!result.IsValid() || size == 0)
            {
                return result;
            }
            if (!chunks)
            {
                std::memcpy(dst, stored.data(), size);
                return result;
            }

            const size_t tableSize = PackageChunkTable::GetRequiredSize(stored, location);
            if (!chunks->Decompress(0, size, stored.subspan(tableSize), dst))
            {
                return {};
            }
            return result;
        }
        catch (...)
        {
            return {};
        }
    }
} // namespace NorvesLib::Core::Asset

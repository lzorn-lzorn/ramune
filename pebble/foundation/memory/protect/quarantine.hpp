//
// quarantine.hpp — 编译期可选 UAF 隔离队列
//
// 开关 NEWMEM_ENABLE_UAF_QUARANTINE。释放的块不立即归还, 先入分片无锁环
// 延迟复用; 分片字节预算耗尽时批量排水。延迟窗口内对已释放块的访问
// (配合 Guards 的投毒)有更高的检出概率; 关闭时为零开销纯别名。
//

#pragma once

#include <array>
#include <atomic>

#include <foundation/type.hpp>

#include <foundation/memory/core/build.hpp>
#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/core/mpmc_ring.hpp>

#if NEWMEM_ENABLE_UAF_QUARANTINE

namespace pebble::foundation::memory {

struct quarantine_entry {
    void* Ptr{};
    usize Size{};
    usize Align{};
};

template<alloc_strategy InnerStrategy>
class quarantine_strategy {
    static constexpr usize ShardCount  = 32;
    static constexpr usize RingCapacity = 1024;
    static constexpr usize BudgetBytes  = 512 * 1024;

    struct alignas(CacheLineSize) shard {
        mpmc_ring<quarantine_entry, RingCapacity> Ring{};
        std::atomic<usize>                        Bytes{0};
    };

public:
    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& Hints) {
        return Inner.allocate(Size, Align, Hints);
    }

    void deallocate(void* Ptr, usize Size, usize Align) noexcept {
        if (!Ptr) return;
        // Size=0 表示"未知尺寸"(heap::deallocate 默认 / 无尺寸 operator delete):
        // 须经内层反查真实尺寸记账, 否则字节预算永不增长, 排水退化为仅靠
        // 环容量兜底(32 分片 × 1024 项滞留, 中块场景可达数十 GB 不归还)。
        usize const RealSize = Size != 0 ? Size : Inner.usableSize(Ptr);
        shard& Shard = getShardFor(Ptr);
        Shard.Bytes.fetch_add(RealSize, std::memory_order_relaxed);

        quarantine_entry Entry{Ptr, RealSize, Align};
        if (!Shard.Ring.tryPush(Entry)) {
            // 环满: 挤出一个最老的并真正释放, 再重试一次
            quarantine_entry Evicted{};
            if (Shard.Ring.tryPop(Evicted)) {
                Shard.Bytes.fetch_sub(Evicted.Size, std::memory_order_relaxed);
                release(Evicted);
            }
            if (!Shard.Ring.tryPush(Entry)) {
                Shard.Bytes.fetch_sub(RealSize, std::memory_order_relaxed);
                release(Entry);
                return;
            }
        }
        if (Shard.Bytes.load(std::memory_order_relaxed) > BudgetBytes) {
            drain(Shard);
        }
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept { return Inner.usableSize(Ptr); }
    [[nodiscard]] bool   isOwnerOf(void* Ptr) const noexcept { return Inner.isOwnerOf(Ptr); }

    void reset() noexcept {
        if constexpr (resettable<InnerStrategy>) Inner.reset();
    }

    // 确定性排水(帧边界/测试检查点)
    void flushAll() noexcept {
        for (auto& Shard : Shards) drain(Shard);
    }
    void flushThreadQuarantine() noexcept { flushAll(); }

    [[nodiscard]] usize quarantineBytes() const noexcept {
        usize Total = 0;
        for (auto const& Shard : Shards) Total += Shard.Bytes.load(std::memory_order_relaxed);
        return Total;
    }

    [[nodiscard]] InnerStrategy& inner() noexcept { return Inner; }

private:
    void drain(shard& Shard) noexcept {
        quarantine_entry Entry{};
        while (Shard.Ring.tryPop(Entry)) {
            Shard.Bytes.fetch_sub(Entry.Size, std::memory_order_relaxed);
            release(Entry);
        }
    }

    void release(quarantine_entry const& Entry) noexcept {
        Inner.deallocate(Entry.Ptr, Entry.Size, Entry.Align);
    }

    [[nodiscard]] shard& getShardFor(void* Ptr) noexcept {
        usize const Hash = (reinterpret_cast<u64>(Ptr) >> 4) * 0x9E3779B97F4A7C15ull;
        return Shards[Hash % ShardCount];
    }

    InnerStrategy                 Inner{};
    std::array<shard, ShardCount> Shards{};
};

} // namespace pebble::foundation::memory

#else // !NEWMEM_ENABLE_UAF_QUARANTINE

namespace pebble::foundation::memory {
template<alloc_strategy InnerStrategy>
using quarantine_strategy = InnerStrategy;
}

#endif

//
// monitor.hpp — 编译期可选实时监控(计数器 / 事件环 / 实时区间注册表)
//
// 开关 NEWMEM_ENABLE_MONITORING。开启后:
//   * 每实例原子计数器(分配/释放次数、字节、峰值、失败);
//   * 无锁事件环(最近 N 次分配/释放: 指针、尺寸、调用者、帧、标签、线程);
//   * 分片实时注册表(指针 → {尺寸/对齐/调用者/帧/标签/class}), 支持快照
//     与按指针查询 —— 同时是 GC/泄漏检测的"对象清单"基础;
//   调用者地址由门面在监控开启时经 _ReturnAddress 捕获并哈希。
// 关闭时是零开销纯别名。
//

#pragma once

#include <foundation/memory/core/build.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/strategy.hpp>

#if NEWMEM_ENABLE_MONITORING

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/mpmc_ring.hpp>
#include <foundation/memory/core/size_classes.hpp>

namespace pebble::foundation::memory {

// ---------------- 计数器 ----------------
struct monitor_counters {
    alignas(CacheLineSize) std::atomic<u64> AllocCount{0};
    alignas(CacheLineSize) std::atomic<u64> FreeCount{0};
    alignas(CacheLineSize) std::atomic<u64> BytesAlloc{0};
    alignas(CacheLineSize) std::atomic<u64> BytesFree{0};
    alignas(CacheLineSize) std::atomic<u64> PeakBytes{0};
    alignas(CacheLineSize) std::atomic<u64> FailCount{0};

    [[nodiscard]] u64 liveBytes() const noexcept {
        return BytesAlloc.load(std::memory_order_relaxed) - BytesFree.load(std::memory_order_relaxed);
    }
    void noteAlloc(usize Size) noexcept {
        AllocCount.fetch_add(1, std::memory_order_relaxed);
        u64 const Total = BytesAlloc.fetch_add(Size, std::memory_order_relaxed) + Size;
        u64 Peak = PeakBytes.load(std::memory_order_relaxed);
        while (Peak < Total &&
               !PeakBytes.compare_exchange_weak(Peak, Total, std::memory_order_relaxed)) {
        }
    }
};

// ---------------- 事件 ----------------
enum class EMonitorEventType : u8 { Allocate = 0, Deallocate, Fail };

struct monitor_event {
    u64              Timestamp{};
    void*            Ptr{};
    u32              Size{};
    u32              CallSite{};
    u32              Tag{};
    u32              Frame{};
    u16              ThreadId{};
    EMonitorEventType Type{};
};

// ---------------- 实时区间注册表(分片开放寻址, 墓碑复用) ----------------
class allocation_registry {
public:
    struct record {
        std::atomic<u64> Key{0};   // 0=空, 1=墓碑
        u32 Size{};
        u32 Align{};
        u32 CallSite{};
        u32 Tag{};
        u32 Frame{};
        u16 ThreadId{};
        u16 ClassIndex{};
    };

    static constexpr usize ShardCount = 16;
    static constexpr usize SlotCount  = 2048;

    void insert(void* Ptr, usize Size, usize Align, alloc_hints const& Hints, u16 ClassIndex) noexcept {
        if (!Ptr) return;
        u64 const Key = reinterpret_cast<u64>(Ptr);
        shard& Shard = Shards[getHashOf(Key) % ShardCount];
        std::lock_guard Guard(Shard.Lock);

        constexpr usize NoTombstone = static_cast<usize>(-1);
        usize TombstoneIndex = NoTombstone;
        for (usize Probe = 0; Probe < SlotCount; ++Probe) {
            usize const Index = (getHashOf(Key) + Probe) % SlotCount;
            record& Record = Shard.Slots[Index];
            u64 const StoredKey = Record.Key.load(std::memory_order_relaxed);
            if (StoredKey == Key) { overwrite(Record, Key, Size, Align, Hints, ClassIndex); return; }
            if (StoredKey == 0) {
                LiveCount.fetch_add(1, std::memory_order_relaxed);
                overwrite(Record, Key, Size, Align, Hints, ClassIndex);
                return;
            }
            if (StoredKey == 1 && TombstoneIndex == NoTombstone) TombstoneIndex = Index;
        }
        // 全满且无墓碑: 登记容量耗尽, 丢弃并计数(可观测, 不静默)
        if (TombstoneIndex != NoTombstone) {
            LiveCount.fetch_add(1, std::memory_order_relaxed);
            overwrite(Shard.Slots[TombstoneIndex], Key, Size, Align, Hints, ClassIndex);
        } else {
            Dropped.fetch_add(1, std::memory_order_relaxed);
        }
    }

    // 擦除并返回登记的真实尺寸(供监控计数使用; 未登记返回 0)。
    // 不信任调用方尺寸: BytesFree 等统计一律以登记值为准。
    [[nodiscard]] usize erase(void* Ptr) noexcept {
        if (!Ptr) return 0;
        u64 const Key = reinterpret_cast<u64>(Ptr);
        shard& Shard = Shards[getHashOf(Key) % ShardCount];
        std::lock_guard Guard(Shard.Lock);
        for (usize Probe = 0; Probe < SlotCount; ++Probe) {
            record& Record = Shard.Slots[(getHashOf(Key) + Probe) % SlotCount];
            u64 const StoredKey = Record.Key.load(std::memory_order_relaxed);
            if (StoredKey == Key) {
                usize const Size = Record.Size;
                Record.Key.store(1, std::memory_order_relaxed);  // 墓碑
                LiveCount.fetch_sub(1, std::memory_order_relaxed);
                return Size;
            }
            if (StoredKey == 0) return 0;
        }
        return 0;
    }

    [[nodiscard]] record const* find(void* Ptr) const noexcept {
        if (!Ptr) return nullptr;
        u64 const Key = reinterpret_cast<u64>(Ptr);
        shard const& Shard = Shards[getHashOf(Key) % ShardCount];
        std::lock_guard Guard(Shard.Lock);
        for (usize Probe = 0; Probe < SlotCount; ++Probe) {
            record const& Record = Shard.Slots[(getHashOf(Key) + Probe) % SlotCount];
            u64 const StoredKey = Record.Key.load(std::memory_order_relaxed);
            if (StoredKey == Key) return &Record;
            if (StoredKey == 0) return nullptr;
        }
        return nullptr;
    }

    [[nodiscard]] usize liveCount() const noexcept { return LiveCount.load(std::memory_order_relaxed); }

    // 因登记容量耗尽被丢弃的 insert 次数(容量 = ShardCount × SlotCount)
    [[nodiscard]] usize droppedCount() const noexcept { return Dropped.load(std::memory_order_relaxed); }

    // 实时快照: 遍历全部存活记录
    template<class Visitor>
    void snapshot(Visitor&& Callback) const {
        for (shard const& Shard : Shards) {
            std::lock_guard Guard(Shard.Lock);
            for (record const& Record : Shard.Slots) {
                u64 const StoredKey = Record.Key.load(std::memory_order_relaxed);
                if (StoredKey != 0 && StoredKey != 1) Callback(reinterpret_cast<void*>(StoredKey), Record);
            }
        }
    }

private:
    struct alignas(CacheLineSize) shard {
        spin_lock                     Lock{};
        std::array<record, SlotCount> Slots{};
    };

    [[nodiscard]] static usize getHashOf(u64 Key) noexcept {
        return (Key >> 4) * 0x9E3779B97F4A7C15ull;
    }

    static void overwrite(record& Record, u64 Key, usize Size, usize Align,
                          alloc_hints const& Hints, u16 ClassIndex) noexcept {
        Record.Key.store(Key, std::memory_order_relaxed);
        Record.Size = static_cast<u32>(Size);
        Record.Align = static_cast<u32>(Align);
        Record.CallSite = Hints.CallSite;
        Record.Tag = Hints.Tag;
        Record.Frame = Hints.Frame;
        Record.ThreadId = static_cast<u16>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        Record.ClassIndex = ClassIndex;
    }

    std::array<shard, ShardCount> Shards{};
    std::atomic<usize>            LiveCount{0};
    std::atomic<usize>            Dropped{0};   // 容量耗尽丢弃计数(不静默)
};

// ---------------- 装饰策略(监控包裹任意策略) ----------------
// 模板参数 InnerStrategy(被包裹策略类型)与成员 Inner(实例)必须不同名:
// 成员名在类作用域内会遮蔽同名模板参数([temp.local]), 使约束表达式失效。
template<alloc_strategy InnerStrategy>
class monitored_strategy {
    static constexpr usize RingCapacity = 4096;

public:
    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& Hints) {
        u64 const Timestamp = getNowNanoseconds();
        void* Ptr = Inner.allocate(Size, Align, Hints);
        if (Ptr) {
            Counters.noteAlloc(Size);
            u16 const ClassIndex = resolveClassIndex(Size);
            Registry.insert(Ptr, Size, Align, Hints, ClassIndex);
            Ring.tryPush(monitor_event{Timestamp, Ptr, static_cast<u32>(Size), Hints.CallSite,
                                       Hints.Tag, Hints.Frame, getThreadIdHash(), EMonitorEventType::Allocate});
        } else {
            Counters.FailCount.fetch_add(1, std::memory_order_relaxed);
            Ring.tryPush(monitor_event{Timestamp, nullptr, static_cast<u32>(Size), Hints.CallSite,
                                       Hints.Tag, Hints.Frame, getThreadIdHash(), EMonitorEventType::Fail});
        }
        return Ptr;
    }

    void deallocate(void* Ptr, usize Size, usize Align) noexcept {
        // 以登记的真实尺寸计数(不信任调用方尺寸; 调用方常传 0)。
        // 未登记(如容量耗尽被丢弃/陌生指针)回退到调用方尺寸。
        usize const TrackedSize = Registry.erase(Ptr);
        usize const RealSize    = TrackedSize != 0 ? TrackedSize : Size;
        Counters.FreeCount.fetch_add(1, std::memory_order_relaxed);
        Counters.BytesFree.fetch_add(RealSize, std::memory_order_relaxed);
        Ring.tryPush(monitor_event{getNowNanoseconds(), Ptr, static_cast<u32>(RealSize), 0, 0, 0,
                                   getThreadIdHash(), EMonitorEventType::Deallocate});
        Inner.deallocate(Ptr, Size, Align);
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept { return Inner.usableSize(Ptr); }
    [[nodiscard]] bool   isOwnerOf(void* Ptr) const noexcept { return Inner.isOwnerOf(Ptr); }
    void reset() noexcept { if constexpr (resettable<InnerStrategy>) Inner.reset(); }
    void flushAll() noexcept {
        if constexpr (requires(InnerStrategy& Strategy) { Strategy.flushAll(); }) Inner.flushAll();
    }

    // ---------------- 观测入口 ----------------
    [[nodiscard]] InnerStrategy& inner() noexcept { return Inner; }
    [[nodiscard]] monitor_counters const& counters() const noexcept { return Counters; }
    [[nodiscard]] allocation_registry const& registry() const noexcept { return Registry; }
    [[nodiscard]] usize liveCount() const noexcept { return Registry.liveCount(); }

    // 排空事件环(帧边界由驱动调用, Callback 逐条消费)
    template<class Visitor>
    void drainEvents(Visitor&& Callback) noexcept {
        monitor_event Event{};
        while (Ring.tryPop(Event)) Callback(Event);
    }

private:
    [[nodiscard]] static u64 getNowNanoseconds() noexcept {
        return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    [[nodiscard]] static u16 getThreadIdHash() noexcept {
        return static_cast<u16>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    }

    InnerStrategy                          Inner{};
    monitor_counters                       Counters{};
    allocation_registry                    Registry{};
    mpmc_ring<monitor_event, RingCapacity> Ring{};
};

} // namespace pebble::foundation::memory

#else // !NEWMEM_ENABLE_MONITORING —— 零开销别名

namespace pebble::foundation::memory {
template<alloc_strategy InnerStrategy>
using monitored_strategy = InnerStrategy;
}

#endif

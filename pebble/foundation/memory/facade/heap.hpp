//
// heap.hpp — 基础内存分配器门面(通用堆装配)
//
// 三层结构:
//   * basic_heap<Strategy> —— 通用门面模板: 任意 alloc_strategy 装配成
//     标准堆(allocate/tryAllocate/deallocate/reallocate/usableSize/isOwnerOf/
//     reset), 监控开启时捕获调用者地址;
//   * 默认装配(编译期组合, 与监控/保护开关联动):
//       小对象(≤256KB, align≤16) → thread_cache<segregated_strategy<os_source>> 线程局部+中央
//       中对象(≤2MB,  align≤16) → free_list_strategy<os_source>            堆式自由链
//       大/超对齐                → malloc_fallback_strategy               系统直通
//     外层按开关包裹 monitored → quarantine → guarded(全部关闭时纯别名,
//     零开销);
//   * heap —— 默认装配的实例化 + 单例 + 线程退出/排水/监控入口。
//

#pragma once

#include <cstring>
#include <new>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/source/os_source.hpp>
#include <foundation/memory/strategy/routing.hpp>
#include <foundation/memory/strategy/segregated_strategy.hpp>
#include <foundation/memory/strategy/thread_cache.hpp>
#include <foundation/memory/strategy/free_list_strategy.hpp>
#include <foundation/memory/strategy/malloc_fallback.hpp>
#include <foundation/memory/protect/guard.hpp>
#include <foundation/memory/protect/quarantine.hpp>
#include <foundation/memory/monitor/monitor.hpp>

#if defined(_MSC_VER)
#   include <intrin.h>  // _ReturnAddress
#endif

namespace pebble::foundation::memory {

// 调用者地址哈希(仅监控开启时由门面捕获, 符号化离线完成)
[[nodiscard]] inline u32 captureCallSite() noexcept {
#if defined(_MSC_VER)
    u64 const Addr = reinterpret_cast<u64>(_ReturnAddress());
#else
    u64 const Addr = reinterpret_cast<u64>(__builtin_return_address(0));
#endif
    return static_cast<u32>((Addr >> 4) ^ (Addr << 19) ^ getProcessSalt());
}

template<alloc_strategy Strategy>
class basic_heap {
public:
    basic_heap() = default;
    basic_heap(basic_heap const&)            = delete;
    basic_heap& operator=(basic_heap const&) = delete;

    [[nodiscard]] static basic_heap& instance() noexcept {
        // 静态存储单例: 构造路径不经 operator new, 全局 new 替换后无递归
        static basic_heap Heap;
        return Heap;
    }

    // 失败抛 std::bad_alloc(无异常构建则终止)
    [[nodiscard]] void* allocate(usize Size, usize Align = SmallAlign, alloc_hints Hints = {}) {
        if (Size == 0) [[unlikely]] return nullptr;
        if constexpr (MonitoringEnabled) Hints.CallSite = captureCallSite();
        void* Ptr = Impl.allocate(Size, Align, Hints);
        if (!Ptr) raiseBadAlloc();
        if ((Hints.Flags & static_cast<u32>(EAllocFlag::ZeroMem)) != 0) std::memset(Ptr, 0, Size);
        return Ptr;
    }

    // 失败返回 nullptr
    [[nodiscard]] void* tryAllocate(usize Size, usize Align = SmallAlign, alloc_hints Hints = {}) noexcept {
        if (Size == 0) [[unlikely]] return nullptr;
        if constexpr (MonitoringEnabled) Hints.CallSite = captureCallSite();
        void* Ptr = Impl.allocate(Size, Align, Hints);
        if (Ptr && (Hints.Flags & static_cast<u32>(EAllocFlag::ZeroMem)) != 0) std::memset(Ptr, 0, Size);
        return Ptr;
    }

    // size 传 0 表示"未知尺寸"(释放路径经归属反查, 不信任调用方)
    void deallocate(void* Ptr, usize Size = 0, usize Align = SmallAlign) noexcept {
        Impl.deallocate(Ptr, Size, Align);
    }

    // malloc 语义 realloc: 现有容量装得下则原地返回(守卫构建下仅同尺寸原地)
    [[nodiscard]] void* reallocate(void* Ptr, usize OldSize, usize NewSize,
                                   usize Align = SmallAlign, alloc_hints Hints = {}) {
        if (!Ptr) return allocate(NewSize, Align, Hints);
        if (NewSize == 0) {
            deallocate(Ptr, OldSize, Align);
            return nullptr;
        }
        usize const Usable = Impl.usableSize(Ptr);
        if (Usable >= std::max(OldSize, NewSize) && (!GuardsEnabled || NewSize == OldSize)) {
            return Ptr;  // 原地
        }
        void* NewPtr = allocate(NewSize, Align, Hints);
        if (!NewPtr) return nullptr;
        std::memcpy(NewPtr, Ptr, std::min(OldSize, NewSize));
        deallocate(Ptr, OldSize, Align);
        return NewPtr;
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept { return Impl.usableSize(Ptr); }
    [[nodiscard]] bool   isOwnerOf(void* Ptr) const noexcept { return Impl.isOwnerOf(Ptr); }

    void reset() noexcept {
        if constexpr (resettable<Strategy>) Impl.reset();
    }

    // 延迟释放排水(线程缓存 deferred + UAF 隔离队列, 按装配能力自适应)
    void flushDeferredFrees() noexcept {
        if constexpr (requires(Strategy& Alloc) { Alloc.flushAll(); }) Impl.flushAll();
    }

    [[nodiscard]] Strategy& raw() noexcept { return Impl; }
    [[nodiscard]] Strategy const& raw() const noexcept { return Impl; }

private:
    Strategy Impl{};
};

// ---------------------------------------------------------------------------
// 默认装配
// ---------------------------------------------------------------------------
using default_central  = segregated_strategy<os_source>;
using default_small    = thread_cache<default_central>;
using default_medium   = free_list_strategy<os_source, SmallAlign>;
using default_huge     = malloc_fallback_strategy;
using default_routing  = routing<default_central, default_medium, default_huge>;
using default_strategy = monitored_strategy<quarantine_strategy<guarded_strategy<default_routing>>>;

class heap : public basic_heap<default_strategy> {
    using base = basic_heap<default_strategy>;
public:
    // 覆盖: 返回 heap&(基类静态 instance 返回 basic_heap&)
    [[nodiscard]] static heap& instance() noexcept {
        static heap Heap;
        return Heap;
    }

    // 工作线程退出: 排水线程局部堆(并归还其缓存内存) + 隔离队列
    static void onThreadExit() noexcept {
        default_small::onThreadExit();
        // 显式限定基类成员: 否则被本类静态 flushDeferredFrees 隐藏 → 自递归
        instance().base::flushDeferredFrees();
    }

    static void flushDeferredFrees() noexcept {
        instance().base::flushDeferredFrees();
    }

    // 线程局部堆保留字节(诊断)
    [[nodiscard]] static usize threadCacheBytes() noexcept {
        return default_small::self().retainedBytes();
    }

#if NEWMEM_ENABLE_MONITORING
    // ---- 实时监控入口(仅监控构建可见) ----
    [[nodiscard]] static auto& monitor() noexcept { return instance().raw(); }
    [[nodiscard]] static usize liveCount() noexcept { return instance().raw().liveCount(); }
    [[nodiscard]] static auto const& counters() noexcept { return instance().raw().counters(); }
    [[nodiscard]] static auto const& registry() noexcept { return instance().raw().registry(); }
    template<class Visitor>
    static void drainEvents(Visitor&& Callback) noexcept {
        instance().raw().drainEvents(std::forward<Visitor>(Callback));
    }
#endif
};

} // namespace pebble::foundation::memory

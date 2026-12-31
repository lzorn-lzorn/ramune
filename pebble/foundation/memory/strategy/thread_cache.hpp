//
// thread_cache.hpp — 线程局部堆(TLS lookaside)
//
// 与旧 thread_cache 同思路: 命中零共享竞争。对任意满足 central_pool 的后端
// (中央堆)批量取/还块; 超预算先 spill 到次级 deferred 链, 再按批量回流中央,
// 热路径排水批次数有上限。
// 缓存对象经 allocateMetadata(直接 malloc)创建 —— 全局 new 被替换后无自递归。
//

#pragma once

#include <array>
#include <atomic>
#include <cassert>
#include <span>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/size_classes.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::memory {

// 模板参数 CentralPool(中央池类型)与成员 Central(中央池指针)不同名:
// 同名成员在类作用域遮蔽模板参数([temp.local])。
template<central_pool CentralPool>
class thread_cache {
    struct class_cache {
        void*    Head{};
        u32      Count{};
        void*    Deferred{};
        u32      DeferredCount{};
    };

public:
    static constexpr u32 RefillBatch = 64;

    explicit thread_cache(CentralPool* Central) : Central(Central) {}

    thread_cache(thread_cache const&)            = delete;
    thread_cache& operator=(thread_cache const&) = delete;

    // ---------------- alloc_strategy 入口(尺寸→class 映射) ----------------
    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const&) {
        if (Align > SmallAlign || Size == 0) [[unlikely]] return nullptr;
        u16 const ClassIndex = resolveClassIndex(Size);
        if (ClassIndex == InvalidClass) [[unlikely]] return nullptr;
        return allocate(ClassIndex, getClassSize(ClassIndex));
    }

    void deallocate(void* Ptr, usize, usize) noexcept {
        if (!Ptr) return;
        block_info const Info = Central->probeBlock(Ptr);
        if (!Info.Valid) return;
        deallocate(Info.ClassIndex, Info.BlockSize, Ptr);
    }

    [[nodiscard]] void* allocate(u16 ClassIndex, usize BlockSize) {
        class_cache& Cache = Classes[ClassIndex];
        if (void* Ptr = popHead(Cache)) [[likely]] return Ptr;

        refillFromDeferred(ClassIndex);
        if (void* Ptr = popHead(Cache)) return Ptr;

        void* Buf[RefillBatch];
        u32 const N = Central->doFetchBatch(ClassIndex, std::span<void*>(Buf, RefillBatch), RefillBatch);
        if (N == 0) return nullptr;
        for (u32 Index = 0; Index < N; ++Index) pushHead(Cache, Buf[Index]);
        CurrentBytes += usize(N) * BlockSize;
        return popHead(Cache);
    }

    void deallocate(u16 ClassIndex, usize BlockSize, void* Ptr) noexcept {
        class_cache& Cache = Classes[ClassIndex];
        pushHead(Cache, Ptr);
        CurrentBytes += BlockSize;
        if (Cache.Count > getMaxCountFor(ClassIndex, BlockSize)) spillToDeferred(ClassIndex, BlockSize);
        if (DeferredBytes > DeferredBudget) drainDeferredClass(ClassIndex, BlockSize);
    }

    // 预热: 直接预填该类 freelist(启动阶段)
    u32 prefill(u16 ClassIndex, u32 Count) {
        class_cache& Cache = Classes[ClassIndex];
        u32 const Want = std::min<u32>(Count, RefillBatch);
        void* Buf[RefillBatch];
        u32 const N = Central->doFetchBatch(ClassIndex, std::span<void*>(Buf, RefillBatch), Want);
        for (u32 Index = 0; Index < N; ++Index) pushHead(Cache, Buf[Index]);
        CurrentBytes += usize(N) * getClassSize(ClassIndex);
        return N;
    }

    // 帧边界/线程退出: deferred 全量回流中央(保留头部工作集)
    void flushAll() noexcept {
        for (u16 ClassIndex = 0; ClassIndex < NumClasses; ++ClassIndex) {
            drainDeferredClass(ClassIndex, getClassSize(ClassIndex));
        }
    }
    void onIdle() noexcept { flushAll(); }

    [[nodiscard]] usize retainedBytes() const noexcept { return CurrentBytes; }

    // 归属判定/尺寸反查委托中央池(路由层用)
    [[nodiscard]] bool isOwnerOf(void* Ptr) const noexcept { return Central->probeBlock(Ptr).Valid; }
    [[nodiscard]] usize usableSize(void* Ptr) const noexcept {
        block_info const Info = Central->probeBlock(Ptr);
        return Info.Valid ? Info.BlockSize : 0;
    }

    // ---------------- TLS 注册表 ----------------
    static void bindCentral(CentralPool* Central) noexcept {
        GCentral.store(Central, std::memory_order_release);
    }

    [[nodiscard]] static thread_cache& self() noexcept {
        holder& Slot = getSelfHolder();
        if (!Slot.Cache) {
            CentralPool* Pool = GCentral.load(std::memory_order_acquire);
            assert(Pool != nullptr);
            void* Memory = allocateMetadata(sizeof(thread_cache));
            Slot.Cache = new (Memory) thread_cache(Pool);
        }
        return *Slot.Cache;
    }

    static void flushThreadIfExists() noexcept {
        if (holder& Slot = getSelfHolder(); Slot.Cache) Slot.Cache->flushAll();
    }

    // 线程退出: 排水 + 归还缓存对象内存(经 allocateMetadata 创建, 必须显式
    // 归还; 后续再分配会惰性重建)。
    static void onThreadExit() noexcept {
        if (holder& Slot = getSelfHolder(); Slot.Cache) {
            Slot.Cache->flushAll();
            freeMetadata(Slot.Cache);
            Slot.Cache = nullptr;
        }
    }

private:
    struct holder {
        thread_cache* Cache{};
        ~holder() {
            // 线程死亡自动排水 + 归还缓存内存(与 onThreadExit 相同)
            if (Cache) {
                Cache->flushAll();
                freeMetadata(Cache);
                Cache = nullptr;
            }
        }
    };

    [[nodiscard]] static holder& getSelfHolder() noexcept {
        thread_local holder Slot;
        return Slot;
    }

    [[nodiscard]] static u32 getMaxCountFor(u16 ClassIndex, usize BlockSize) noexcept {
        usize const PerClass = MaxBytes / NumClasses;
        usize N = PerClass / BlockSize;
        if (N < 8) N = 8;
        if (N > 1024) N = 1024;
        return static_cast<u32>(N);
    }

    void pushHead(class_cache& Cache, void* Ptr) noexcept {
        *reinterpret_cast<void**>(Ptr) = protectLink(Ptr, Cache.Head);
        Cache.Head = Ptr;
        Cache.Count++;
    }

    [[nodiscard]] void* popHead(class_cache& Cache) noexcept {
        if (!Cache.Head) return nullptr;
        void* Ptr = Cache.Head;
        Cache.Head = protectLink(Ptr, *reinterpret_cast<void**>(Ptr));
        Cache.Count--;
        return Ptr;
    }

    void refillFromDeferred(u16 ClassIndex) {
        class_cache& Cache = Classes[ClassIndex];
        if (!Cache.Deferred) return;
        Cache.Head = Cache.Deferred;
        Cache.Count += Cache.DeferredCount;
        DeferredBytes -= usize(Cache.DeferredCount) * getClassSize(ClassIndex);
        Cache.Deferred = nullptr;
        Cache.DeferredCount = 0;
    }

    void spillToDeferred(u16 ClassIndex, usize BlockSize) {
        class_cache& Cache = Classes[ClassIndex];
        u32 const MaxCount = getMaxCountFor(ClassIndex, BlockSize);
        u32 Added = 0;
        // 从 Head 弹出 (Count - MaxCount) 块转移到 Deferred
        while (Cache.Count > MaxCount && Cache.Head) {
            void* Ptr = popHead(Cache);
            *reinterpret_cast<void**>(Ptr) = protectLink(Ptr, Cache.Deferred);
            Cache.Deferred = Ptr;
            Cache.DeferredCount++;
            Added++;
        }
        DeferredBytes += usize(Added) * BlockSize;
    }

    void drainDeferredClass(u16 ClassIndex, usize BlockSize) {
        class_cache& Cache = Classes[ClassIndex];
        if (!Cache.Deferred) return;
        Central->doReturnBatch(ClassIndex, Cache.Deferred, Cache.DeferredCount);
        DeferredBytes -= usize(Cache.DeferredCount) * BlockSize;
        Cache.Deferred = nullptr;
        Cache.DeferredCount = 0;
    }

    static constexpr usize MaxBytes   = 4 * 1024 * 1024;         // 线程局部预算
    static constexpr usize DeferredBudgetLimit = MaxBytes / 2;  // deferred 预算

    CentralPool* Central{};
    std::array<class_cache, NumClasses> Classes{};
    usize CurrentBytes{};
    usize DeferredBytes{};
    usize DeferredBudget = DeferredBudgetLimit;
    inline static std::atomic<CentralPool*> GCentral{nullptr};
};

} // namespace pebble::foundation::memory

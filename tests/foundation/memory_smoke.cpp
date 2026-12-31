//
// memory_smoke.cpp — 内存子系统冒烟/压力测试(Catch2)
//
// 覆盖: 通用堆小/中/大对象、多线程竞争、realloc/usableSize、帧分配器
// 双缓冲与嵌套 mark、栈式/堆式策略、多段不连续来源、静态缓冲来源、
// GC 组件(gcNew/gcDelete/句柄表/根集)、监控快照(监控构建)。
//
// 同一源码注册为两个 ctest 目标(见 tests/foundation/CMakeLists.txt):
//   * test_memory_smoke          —— 监控+守卫+空闲链保护+UAF 隔离全开
//   * test_memory_smoke_baseline —— 全部关闭(零开销基线)
//

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <thread>
#include <vector>

#include <foundation/type.hpp>

#include <foundation/memory/facade/heap.hpp>
#include <foundation/memory/facade/frame_heap.hpp>
#include <foundation/memory/facade/std_allocator.hpp>
#include <foundation/memory/gc/gc_header.hpp>
#include <foundation/memory/gc/gc_handle.hpp>
#include <foundation/memory/gc/root_registry.hpp>
#include <foundation/memory/source/os_source.hpp>
#include <foundation/memory/source/segment_list_source.hpp>
#include <foundation/memory/source/static_arena_source.hpp>
#include <foundation/memory/strategy/bump_strategy.hpp>
#include <foundation/memory/strategy/free_list_strategy.hpp>

using namespace pebble::foundation::memory;

// ---------------- GC 类型注册(文件级) ----------------
struct gc_node {
    gc_node* Next{};
    i32      Value{};
};
NEWMEM_GC_TYPE_PTRS(gc_node, offsetof(gc_node, Next));

// ---------------- 通用堆基本语义 ----------------
TEST_CASE("memory/heap: 小/中/大对象与 realloc", "[foundation][memory]") {
    INFO("monitoring=" << MonitoringEnabled << " guards=" << GuardsEnabled
         << " freelist-protect=" << FreelistProtectionEnabled
         << " uaf-quarantine=" << UafQuarantineEnabled);
    heap& EngineHeap = heap::instance();

    // 小对象(线程缓存路径)
    std::vector<void*> Ptrs;
    for (i32 Index = 0; Index < 10000; ++Index) {
        void* Ptr = EngineHeap.allocate((Index % 128) + 1, 16);
        REQUIRE(Ptr != nullptr);
        std::memset(Ptr, 0xAB, (Index % 128) + 1);
        REQUIRE(EngineHeap.isOwnerOf(Ptr));
        REQUIRE(EngineHeap.usableSize(Ptr) >= usize((Index % 128) + 1));
        Ptrs.push_back(Ptr);
    }
    for (void* Ptr : Ptrs) EngineHeap.deallocate(Ptr, 0);  // 尺寸缺失路径(反查)
    Ptrs.clear();

    // 中对象(堆式自由链, 检验合并/拆分)
    for (i32 Index = 0; Index < 2000; ++Index) {
        void* Ptr = EngineHeap.allocate(300 * 1024 + (Index % 512), 16);
        REQUIRE(Ptr != nullptr);
        std::memset(Ptr, 0x5A, 1024);
        REQUIRE(EngineHeap.isOwnerOf(Ptr));
        Ptrs.push_back(Ptr);
    }
    for (void* Ptr : Ptrs) EngineHeap.deallocate(Ptr, 0);
    Ptrs.clear();

    // 大对象(系统直通)与超对齐
    void* Big = EngineHeap.allocate(4 * 1024 * 1024, 16);
    REQUIRE(Big != nullptr);
    std::memset(Big, 0x33, 4096);
    EngineHeap.deallocate(Big, 4 * 1024 * 1024);

    void* OverAligned = EngineHeap.allocate(1024, 64);
    REQUIRE(OverAligned != nullptr);
    REQUIRE(reinterpret_cast<u64>(OverAligned) % 64 == 0);
    REQUIRE(EngineHeap.isOwnerOf(OverAligned));  // 超对齐块头偏移固定: 反查必须命中
    REQUIRE(EngineHeap.usableSize(OverAligned) >= 1024);
    EngineHeap.deallocate(OverAligned, 1024, 64);

    // realloc
    void* Ptr = EngineHeap.allocate(100, 16);
    std::memset(Ptr, 0x11, 100);
    void* Ptr2 = EngineHeap.reallocate(Ptr, 100, 200, 16);
    REQUIRE(Ptr2 != nullptr);
    REQUIRE(std::memcmp(Ptr2, "\x11\x11\x11", 3) == 0);
    void* Ptr3 = EngineHeap.reallocate(Ptr2, 200, 64, 16);
    REQUIRE(Ptr3 != nullptr);
    REQUIRE(std::memcmp(Ptr3, "\x11\x11\x11", 3) == 0);
    EngineHeap.deallocate(Ptr3, 64);
}

// ---------------- 栈式/堆式策略 + 多段不连续来源 ----------------
TEST_CASE("memory/strategy: bump 与多段自由链", "[foundation][memory]") {
    // 栈式 bump over 自带存储的静态缓冲(零 syscall)
    bump_strategy<static_arena<256 * 1024>> Bump(64 * 1024);
    void* A = Bump.allocate(1000, 16);
    void* B = Bump.allocate(2000, 32);
    REQUIRE(A != nullptr);
    REQUIRE(B != nullptr);
    REQUIRE(Bump.isOwnerOf(A));
    REQUIRE(Bump.isOwnerOf(B));

    auto Mark = Bump.mark();
    void* C = Bump.allocate(500, 16);
    REQUIRE(C != nullptr);
    Bump.release(Mark);
    void* C2 = Bump.allocate(500, 16);
    REQUIRE(C2 == C);  // 回卷复用

    Bump.reset();
    void* A2 = Bump.allocate(4096, 16);
    REQUIRE(A2 == A);  // reset 复用

    // 堆式自由链 over 多段不连续来源(总容量 144KB, 请求合计 ~86KB)
    segment_list_source<4> Segments;
    alignas(16) static std::byte S1[64 * 1024];
    alignas(16) static std::byte S2[32 * 1024];
    alignas(16) static std::byte S3[48 * 1024];
    REQUIRE(Segments.add(S1, sizeof(S1)));
    REQUIRE(Segments.add(S2, sizeof(S2)));
    REQUIRE(Segments.add(S3, sizeof(S3)));

    free_list_strategy<segment_list_source<4>, 16> FreeList(Segments, 16 * 1024);

    // 对齐契约: Align 为 2 的幂(≥8): 偏移字使反查/释放与调用方对齐无关
    void* Aligned8 = FreeList.allocate(100, 8);
    REQUIRE(Aligned8 != nullptr);
    REQUIRE(FreeList.isOwnerOf(Aligned8));
    REQUIRE(FreeList.usableSize(Aligned8) >= 100);
    FreeList.deallocate(Aligned8, 0, 0);  // 尺寸/对齐都可为 0: 偏移字恢复块头

    // 超 MinAlign 对齐(32): pad 吸收, 用户指针满足对齐
    void* Aligned32 = FreeList.allocate(64, 32);
    REQUIRE(Aligned32 != nullptr);
    REQUIRE(reinterpret_cast<u64>(Aligned32) % 32 == 0);
    REQUIRE(FreeList.isOwnerOf(Aligned32));
    REQUIRE(FreeList.usableSize(Aligned32) >= 64);
    FreeList.deallocate(Aligned32, 0, 0);

    std::vector<void*> FreePtrs;
    for (i32 Index = 0; Index < 100; ++Index) {
        void* Ptr = FreeList.allocate((Index % 100) * 16 + 32, 16);
        REQUIRE(Ptr != nullptr);
        FreePtrs.push_back(Ptr);
    }
    for (i32 Index = 0; Index < 100; ++Index) FreeList.deallocate(FreePtrs[Index], 0, 16);
    // 全部归还后应可再次全额分配(合并+跨段正确)
    for (i32 Index = 0; Index < 100; ++Index) {
        void* Ptr = FreeList.allocate((Index % 100) * 16 + 32, 16);
        REQUIRE(Ptr != nullptr);
        FreePtrs[Index] = Ptr;
    }
    for (void* Ptr : FreePtrs) FreeList.deallocate(Ptr, 0, 16);
}

// ---------------- 帧分配器 ----------------
TEST_CASE("memory/frame: 双缓冲与嵌套 mark", "[foundation][memory]") {
    heap& EngineHeap = heap::instance();
    frame_heap::bind(&EngineHeap, 256 * 1024);

    frame_heap::beginFrame(0);
    void* Ptr0 = frame_heap::allocate(4096, 16);
    REQUIRE(Ptr0 != nullptr);
    auto Mark = frame_heap::mark();
    void* Ptr1 = frame_heap::allocate(8192, 16);
    REQUIRE(Ptr1 != nullptr);
    frame_heap::release(Mark);

    frame_heap::beginFrame(1);
    void* Ptr2 = frame_heap::allocate(4096, 16);
    REQUIRE(Ptr2 != nullptr);
    frame_heap::reset();  // 回收帧 0 缓冲(契约: 其消费者已完成)
    REQUIRE(frame_heap::stats().Frame == 1);

    frame_heap::beginFrame(2);
    void* Ptr3 = frame_heap::allocate(1024, 16);
    REQUIRE(Ptr3 != nullptr);
    frame_heap::reset();
    frame_heap::onThreadExit();
}

// ---------------- GC 组件 ----------------
TEST_CASE("memory/gc: 句柄表/根集/类型描述符", "[foundation][memory]") {
    heap& EngineHeap = heap::instance();
    gc_node* Node1 = gcNew<gc_node>(EngineHeap, nullptr, 1);
    gc_node* Node2 = gcNew<gc_node>(EngineHeap, Node1, 2);
    REQUIRE(Node1 != nullptr);
    REQUIRE(Node2 != nullptr);
    REQUIRE(Node1->Value == 1);
    REQUIRE(Node2->Value == 2);
    REQUIRE(Node2->Next == Node1);

    // 根集登记 + 遍历
    root_guard<gc_node> Root(Node2);
    usize RootCount = 0;
    root_registry::global().forEach([&](void*) { RootCount++; });
    REQUIRE(RootCount >= 1);

    // 句柄表 + 句柄指针 + 模拟搬移
    handle_table Table;
    gc_handle<gc_node> Handle = gc_handle<gc_node>::make(&Table, Node2, typeIdOf<gc_node>());
    REQUIRE(Handle.get() == Node2);
    REQUIRE(Handle.typeId() == typeIdOf<gc_node>());

    gc_node Moved{nullptr, 42};  // 模拟搬移: 新地址
    Table.setPtr(Handle.index(), &Moved);
    REQUIRE(Handle.get() == &Moved);
    Handle.release();
    REQUIRE(Table.get(0) == nullptr);

    // 类型描述符
    type_descriptor const* Descriptor = type_registry::instance().getById(typeIdOf<gc_node>());
    REQUIRE(Descriptor != nullptr);
    REQUIRE(Descriptor->Size == sizeof(gc_node));
    REQUIRE(Descriptor->PointerCount == 1);

    gcDelete(EngineHeap, Node2);
    gcDelete(EngineHeap, Node1);
}

// ---------------- 多线程竞争(线程局部堆 + 中央堆) ----------------
TEST_CASE("memory/concurrency: 多线程竞争", "[foundation][memory]") {
    heap& EngineHeap = heap::instance();
    constexpr i32 ThreadCount = 4;
    constexpr i32 IterCount = 2000;   // 峰值存活 ~2.4GB(中块 64KB..1.28MB × 半数)
    std::vector<std::thread> Threads;
    for (i32 ThreadIndex = 0; ThreadIndex < ThreadCount; ++ThreadIndex) {
        Threads.emplace_back([&EngineHeap, ThreadIndex] {
            std::vector<void*> Mine;
            Mine.reserve(IterCount);
            for (i32 Index = 0; Index < IterCount; ++Index) {
                bool const IsSmall = ((Index * 2654435761u + ThreadIndex * 97u) % 2 == 0);
                usize const Size = IsSmall
                    ? ((Index % 200) + 1)                       // 小(线程缓存+中央)
                    : ((Index % 20) + 1) * 64 * 1024;           // 中(堆式自由链)
                void* Ptr = EngineHeap.allocate(Size, 16);
                if (!Ptr) { std::abort(); }                     // 线程内不使用 REQUIRE
                std::memset(Ptr, 0x7E, Size < 64 ? Size : 64);
                if ((Index & 1) == 0) EngineHeap.deallocate(Ptr, Size);
                else Mine.push_back(Ptr);
            }
            for (void* Ptr : Mine) EngineHeap.deallocate(Ptr, 0);
        });
    }
    for (auto& Thread : Threads) Thread.join();
    heap::onThreadExit();
}

// ---------------- 监控(仅监控构建执行断言) ----------------
TEST_CASE("memory/monitor: 计数器与注册表", "[foundation][memory]") {
#if NEWMEM_ENABLE_MONITORING
    heap& EngineHeap = heap::instance();
    usize const BeforeCount = heap::liveCount();
    void* Ptr = EngineHeap.allocate(1234, 16);
    REQUIRE(heap::liveCount() == BeforeCount + 1);
    auto const* Record = heap::monitor().registry().find(Ptr);  // 实时查询
    REQUIRE(Record != nullptr);
    u64 const BytesFreeBefore = heap::counters().BytesFree.load();
    EngineHeap.deallocate(Ptr, 0);   // 尺寸缺失路径: 计数必须用登记尺寸
    REQUIRE(heap::liveCount() == BeforeCount);
    REQUIRE(heap::counters().BytesFree.load() == BytesFreeBefore + 1234);

    usize EventCount = 0;
    heap::drainEvents([&](monitor_event const&) { EventCount++; });
    (void)EventCount;
    auto const& Counters = heap::counters();
    REQUIRE(Counters.AllocCount.load() > 0);
    (void)heap::monitor().registry().droppedCount();  // 容量耗尽丢弃计数可查询
#endif
}

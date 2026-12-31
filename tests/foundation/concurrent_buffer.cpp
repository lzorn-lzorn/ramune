//
// concurrent_buffer 单元测试:
//   - 四种策略(SingleThread/SPSC/MPSC/MPMC)的功能、异常、移动语义与并发压力;
//   - 内存分配器接入(元素存储 + 槽位状态数组均走分配器, 失败抛 bad_alloc);
//   - 迭代器接口已被移除(编译期验证).
//

#include <catch2/catch_test_macros.hpp>

#include <foundation/concurrent/concurrent_buffer.hpp>
#include <foundation/memory/facade/std_allocator.hpp>

#include <algorithm>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using pebble::foundation::ERingBufferPolicy;
using pebble::foundation::concurrent_buffer;
using pebble::foundation::memory::default_allocator;

template <typename T, ERingBufferPolicy P>
using st_buffer = concurrent_buffer<T, std::allocator<T>, P>;

// ---------------------------------------------------------------------------
// 辅助类型
// ---------------------------------------------------------------------------

namespace {

/// 编译期验证: 四种策略都不再暴露迭代器接口(begin/end/iterator 等)
template <typename Buffer>
concept has_iterator_api = requires(Buffer& B, const Buffer& CB) {
    typename Buffer::iterator;
    typename Buffer::const_iterator;
    B.begin();
    CB.begin();
    B.cbegin();
    B.rbegin();
    CB.rend();
};

static_assert(!has_iterator_api<st_buffer<int, ERingBufferPolicy::SingleThread>>);
static_assert(!has_iterator_api<st_buffer<int, ERingBufferPolicy::SPSC>>);
static_assert(!has_iterator_api<st_buffer<int, ERingBufferPolicy::MPSC>>);
static_assert(!has_iterator_api<st_buffer<int, ERingBufferPolicy::MPMC>>);

/// 不可移动/不可拷贝: 验证 emplaceBack 原地构造
struct non_movable {
    int Value;

    explicit non_movable(int InValue)
        : Value(InValue) {
    }
    non_movable(const non_movable&)            = delete;
    non_movable& operator=(const non_movable&) = delete;
    non_movable(non_movable&&)                 = delete;
    non_movable& operator=(non_movable&&)      = delete;
};

/// 非平凡析构(用户提供析构函数): 验证析构经分配器/clear 正确执行
struct counted_type {
    static inline usize Alive {0};

    int Value;

    explicit counted_type(int InValue = 0)
        : Value(InValue) {
        ++Alive;
    }
    counted_type(const counted_type& Other)
        : Value(Other.Value) {
        ++Alive;
    }
    counted_type(counted_type&& Other) noexcept
        : Value(Other.Value) {
        ++Alive;
    }
    ~counted_type() {
        --Alive;
    }
};

/// 构造可能抛出的类型: 验证"先构造后认领"的异常安全
struct explosive {
    static inline bool ShouldThrow {false};

    int Value {0};

    explosive() {
        if (ShouldThrow) {
            throw std::runtime_error("explosive: boom");
        }
    }

    explicit explosive(int InValue)
        : Value(InValue) {
    }

    explosive(const explosive& Other)
        : Value(Other.Value) {
    }
    explosive(explosive&& Other) noexcept
        : Value(Other.Value) {
    }
    explosive& operator=(const explosive&)     = default;
    explosive& operator=(explosive&&) noexcept = default;
};

/// 共享计数(rebind 后仍是同一份统计)的追踪分配器
struct alloc_stats {
    usize AllocCalls {0};
    usize DeallocCalls {0};
    usize ConstructCalls {0};
    usize DestroyCalls {0};
    usize LiveBytes {0};
};

template <typename T>
struct tracking_allocator {
    using value_type                             = T;
    using propagate_on_container_move_assignment = std::true_type;
    using is_always_equal                        = std::false_type;

    alloc_stats* Stats {nullptr};

    tracking_allocator() = default;
    explicit tracking_allocator(alloc_stats* InStats)
        : Stats(InStats) {
    }

    template <typename U>
    tracking_allocator(const tracking_allocator<U>& Other) noexcept
        : Stats(Other.Stats) {
    }

    T* allocate(usize N) {
        if (Stats) {
            ++Stats->AllocCalls;
            Stats->LiveBytes += N * sizeof(T);
        }
        return std::allocator<T> {}.allocate(N);
    }

    void deallocate(T* Ptr, usize N) noexcept {
        if (Stats) {
            ++Stats->DeallocCalls;
            Stats->LiveBytes -= N * sizeof(T);
        }
        std::allocator<T> {}.deallocate(Ptr, N);
    }

    template <typename U, typename... Args>
    void construct(U* Ptr, Args&&... InArgs) {
        if (Stats) {
            ++Stats->ConstructCalls;
        }
        std::construct_at(Ptr, std::forward<Args>(InArgs)...);
    }

    template <typename U>
    void destroy(U* Ptr) noexcept {
        if (Stats) {
            ++Stats->DestroyCalls;
        }
        std::destroy_at(Ptr);
    }

    friend bool operator==(const tracking_allocator& A, const tracking_allocator& B) = default;
};

/// 总是返回 nullptr 的分配器: 验证分配失败上报 bad_alloc
template <typename T>
struct null_allocator {
    using value_type = T;

    null_allocator() = default;

    template <typename U>
    null_allocator(const null_allocator<U>&) noexcept {
    }

    T* allocate(usize) {
        return nullptr;
    }

    void deallocate(T*, usize) noexcept {
    }

    friend bool operator==(const null_allocator&, const null_allocator&) = default;
};

/// 第二次分配返回 nullptr: 验证槽位状态数组分配失败时主存储被正确回收.
/// 计数经指针共享(rebind 后仍指向同一处).
template <typename T>
struct fail_second_allocator {
    using value_type = T;

    usize* SharedCalls {nullptr};

    fail_second_allocator() = default;
    explicit fail_second_allocator(usize* InCalls)
        : SharedCalls(InCalls) {
    }

    template <typename U>
    fail_second_allocator(const fail_second_allocator<U>& Other) noexcept
        : SharedCalls(Other.SharedCalls) {
    }

    T* allocate(usize N) {
        if (SharedCalls && ++*SharedCalls > 1) {
            return nullptr;
        }
        return std::allocator<T> {}.allocate(N);
    }

    void deallocate(T* Ptr, usize N) noexcept {
        std::allocator<T> {}.deallocate(Ptr, N);
    }

    friend bool operator==(const fail_second_allocator&, const fail_second_allocator&) = default;
};

/// 带状态、不传播、非恒等的分配器: 验证移动语义中的分配器兼容性检查
template <typename T>
struct stateful_allocator {
    using value_type                             = T;
    using propagate_on_container_move_assignment = std::false_type;
    using is_always_equal                        = std::false_type;

    int Id {0};

    stateful_allocator() = default;
    explicit stateful_allocator(int InId)
        : Id(InId) {
    }

    template <typename U>
    stateful_allocator(const stateful_allocator<U>& Other) noexcept
        : Id(Other.Id) {
    }

    T* allocate(usize N) {
        return std::allocator<T> {}.allocate(N);
    }

    void deallocate(T* Ptr, usize N) noexcept {
        std::allocator<T> {}.deallocate(Ptr, N);
    }

    friend bool operator==(const stateful_allocator& A, const stateful_allocator& B) = default;
};

} // namespace

// ---------------------------------------------------------------------------
// 公共: 容量校验 / 迭代器移除
// ---------------------------------------------------------------------------

TEST_CASE("concurrent_buffer: capacity must be power of two", "[concurrent_buffer][validation]") {
    for (usize C : {0u, 3u, 6u, 15u, 4097u}) {
        REQUIRE_THROWS_AS((st_buffer<int, ERingBufferPolicy::SingleThread>(C)), std::invalid_argument);
        REQUIRE_THROWS_AS((st_buffer<int, ERingBufferPolicy::SPSC>(C)), std::invalid_argument);
        REQUIRE_THROWS_AS((st_buffer<int, ERingBufferPolicy::MPSC>(C)), std::invalid_argument);
        REQUIRE_THROWS_AS((st_buffer<int, ERingBufferPolicy::MPMC>(C)), std::invalid_argument);
    }

    REQUIRE_NOTHROW(st_buffer<int, ERingBufferPolicy::SingleThread>(8));
    REQUIRE_NOTHROW(st_buffer<int, ERingBufferPolicy::SPSC>(8));
    REQUIRE_NOTHROW(st_buffer<int, ERingBufferPolicy::MPSC>(8));
    REQUIRE_NOTHROW(st_buffer<int, ERingBufferPolicy::MPMC>(8));
}

TEST_CASE("concurrent_buffer: iterator API is not exposed", "[concurrent_buffer][api]") {
    SUCCEED("已通过编译期 static_assert 验证: 四种策略均不暴露迭代器接口");
}

// ---------------------------------------------------------------------------
// SingleThread
// ---------------------------------------------------------------------------

TEST_CASE("SingleThread: FIFO push/pop and boundary checks", "[concurrent_buffer][SingleThread]") {
    st_buffer<int, ERingBufferPolicy::SingleThread> Buf(8);

    REQUIRE(Buf.isEmpty());
    REQUIRE(Buf.getSize() == 0);
    REQUIRE(Buf.getCapacity() == 8);
    REQUIRE(Buf.getMaxSize() > 0);

    for (int I = 1; I <= 8; ++I) {
        Buf.pushBack(I);
    }
    REQUIRE(Buf.isFull());
    REQUIRE(Buf.getSize() == 8);
    REQUIRE(Buf.front() == 1);
    REQUIRE(Buf.back() == 8);

    REQUIRE_THROWS_AS(Buf.pushBack(9), std::out_of_range);
    REQUIRE_THROWS_AS(Buf.emplaceBack(9), std::out_of_range);

    for (int I = 1; I <= 8; ++I) {
        REQUIRE(Buf.front() == I);
        Buf.pop_front();
    }
    REQUIRE(Buf.isEmpty());
    REQUIRE_THROWS_AS(Buf.pop_front(), std::out_of_range);
    REQUIRE_THROWS_AS(Buf.front(), std::out_of_range);
    REQUIRE_THROWS_AS(Buf.back(), std::out_of_range);
}

TEST_CASE("SingleThread: emplaceBack constructs in place", "[concurrent_buffer][SingleThread]") {
    st_buffer<non_movable, ERingBufferPolicy::SingleThread> Buf(4);

    non_movable& Ref = Buf.emplaceBack(42);
    REQUIRE(Ref.Value == 42);
    REQUIRE(Buf.front().Value == 42);

    Buf.emplaceBack(43);
    Buf.pop_front();
    REQUIRE(Buf.front().Value == 43);
    Buf.pop_front();
    REQUIRE(Buf.isEmpty());
}

TEST_CASE("SingleThread: move-only elements", "[concurrent_buffer][SingleThread]") {
    st_buffer<std::unique_ptr<int>, ERingBufferPolicy::SingleThread> Buf(4);

    Buf.pushBack(std::make_unique<int>(1));
    Buf.emplaceBack(new int(2));

    int FrontValue = *Buf.front();
    REQUIRE(FrontValue == 1);
    Buf.pop_front();
    FrontValue = *Buf.front();
    REQUIRE(FrontValue == 2);
    Buf.pop_front();
    REQUIRE(Buf.isEmpty());
}

TEST_CASE("SingleThread: linearize views across wrap", "[concurrent_buffer][SingleThread]") {
    st_buffer<int, ERingBufferPolicy::SingleThread> Buf(8);
    for (int I = 1; I <= 8; ++I) {
        Buf.pushBack(I);
    }
    Buf.pop_front();
    Buf.pop_front();
    Buf.pop_front();                          // Head = 3, 剩余 4..8
    Buf.pushBack(9);
    Buf.pushBack(10);
    Buf.pushBack(11);                         // 槽位 0,1,2

    auto [First, Second] = Buf.getLinearizeViews();
    REQUIRE(First.size() == 5);
    REQUIRE(Second.size() == 3);

    std::vector<int> Got(First.begin(), First.end());
    Got.insert(Got.end(), Second.begin(), Second.end());
    REQUIRE(Got == std::vector<int> {4, 5, 6, 7, 8, 9, 10, 11});

    const auto& CBuf = Buf;
    auto [CFirst, CSecond] = CBuf.getLinearizeViews();
    REQUIRE(CFirst.size() == 5);
    REQUIRE(CSecond.size() == 3);

    Buf.clear();
    REQUIRE(Buf.isEmpty());
    auto [E1, E2] = Buf.getLinearizeViews();
    REQUIRE(E1.empty());
    REQUIRE(E2.empty());
}

TEST_CASE("SingleThread: clear and destructor destroy elements", "[concurrent_buffer][SingleThread]") {
    counted_type::Alive = 0;
    {
        st_buffer<counted_type, ERingBufferPolicy::SingleThread> Buf(8);
        for (int I = 0; I < 5; ++I) {
            Buf.pushBack(counted_type(I));
        }
        REQUIRE(counted_type::Alive == 5);

        Buf.pop_front();
        REQUIRE(counted_type::Alive == 4);

        Buf.clear();
        REQUIRE(counted_type::Alive == 0);
        REQUIRE(Buf.isEmpty());

        Buf.pushBack(counted_type(1));
        Buf.pushBack(counted_type(2));
        REQUIRE(counted_type::Alive == 2);
    }
    REQUIRE(counted_type::Alive == 0); // 析构函数销毁剩余元素
}

TEST_CASE("SingleThread: move semantics", "[concurrent_buffer][SingleThread]") {
    st_buffer<int, ERingBufferPolicy::SingleThread> A(8);
    for (int I = 1; I <= 4; ++I) {
        A.pushBack(I);
    }

    st_buffer<int, ERingBufferPolicy::SingleThread> B(std::move(A));
    REQUIRE(B.getSize() == 4);
    REQUIRE(B.front() == 1);
    REQUIRE(A.isEmpty());
    REQUIRE(A.getCapacity() == 0);

    st_buffer<int, ERingBufferPolicy::SingleThread> C(8);
    C.pushBack(99);
    C = std::move(B);
    REQUIRE(C.getSize() == 4);
    REQUIRE(C.front() == 1);
    REQUIRE(B.getCapacity() == 0);
}

// ---------------------------------------------------------------------------
// SPSC
// ---------------------------------------------------------------------------

TEST_CASE("SPSC: tryPush/tryPop roundtrip", "[concurrent_buffer][SPSC]") {
    st_buffer<int, ERingBufferPolicy::SPSC> Buf(4);

    REQUIRE_FALSE(Buf.tryPop().has_value());
    REQUIRE(Buf.isEmpty());

    for (int I = 1; I <= 4; ++I) {
        REQUIRE(Buf.tryPush(I));
    }
    REQUIRE(Buf.isFull());
    REQUIRE_FALSE(Buf.tryPush(5));

    for (int I = 1; I <= 4; ++I) {
        auto V = Buf.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == I);
    }
    REQUIRE(Buf.isEmpty());
    REQUIRE_FALSE(Buf.tryPop().has_value());
}

TEST_CASE("SPSC: single producer single consumer stress, order preserved", "[concurrent_buffer][SPSC]") {
    constexpr usize N = 200'000;
    st_buffer<int, ERingBufferPolicy::SPSC> Buf(1024);

    std::vector<usize> Violations;

    std::thread Producer([&] {
        for (usize I = 1; I <= N; ++I) {
            while (!Buf.tryPush(static_cast<int>(I))) {
                std::this_thread::yield();
            }
        }
    });

    std::thread Consumer([&] {
        usize Next = 1;
        while (Next <= N) {
            if (auto V = Buf.tryPop()) {
                if (*V != static_cast<int>(Next)) {
                    Violations.push_back(Next);
                }
                ++Next;
            }
        }
    });

    Producer.join();
    Consumer.join();

    REQUIRE(Violations.empty());
    REQUIRE(Buf.isEmpty());
}

TEST_CASE("SPSC: move-only elements and move semantics", "[concurrent_buffer][SPSC]") {
    st_buffer<std::unique_ptr<int>, ERingBufferPolicy::SPSC> Buf(8);

    REQUIRE(Buf.tryPush(std::make_unique<int>(1)));
    REQUIRE(Buf.tryPush(std::make_unique<int>(2)));

    auto V1 = Buf.tryPop();
    REQUIRE(V1.has_value());
    int Popped1 = **V1;
    REQUIRE(Popped1 == 1);

    st_buffer<std::unique_ptr<int>, ERingBufferPolicy::SPSC> Buf2(std::move(Buf));
    auto V2 = Buf2.tryPop();
    REQUIRE(V2.has_value());
    int Popped2 = **V2;
    REQUIRE(Popped2 == 2);
    REQUIRE_FALSE(Buf2.tryPop().has_value());

    REQUIRE(Buf.isEmpty());
    REQUIRE(Buf.getCapacity() == 0);
}

TEST_CASE("SPSC: emplace and linearize views", "[concurrent_buffer][SPSC]") {
    st_buffer<int, ERingBufferPolicy::SPSC> Buf(8);
    for (int I = 1; I <= 8; ++I) {
        REQUIRE(Buf.tryEmplace(I));
    }
    for (int I = 0; I < 3; ++I) {
        Buf.tryPop();
    }
    REQUIRE(Buf.tryEmplace(9));
    REQUIRE(Buf.tryEmplace(10));
    REQUIRE(Buf.tryEmplace(11));

    auto [First, Second] = Buf.getLinearizeViews();
    REQUIRE(First.size() == 5);
    REQUIRE(Second.size() == 3);

    std::vector<int> Got(First.begin(), First.end());
    Got.insert(Got.end(), Second.begin(), Second.end());
    REQUIRE(Got == std::vector<int> {4, 5, 6, 7, 8, 9, 10, 11});
}

// ---------------------------------------------------------------------------
// MPSC
// ---------------------------------------------------------------------------

TEST_CASE("MPSC: roundtrip and capacity limits", "[concurrent_buffer][MPSC]") {
    st_buffer<int, ERingBufferPolicy::MPSC> Buf(4);

    REQUIRE_FALSE(Buf.tryPop().has_value());
    for (int I = 0; I < 4; ++I) {
        REQUIRE(Buf.tryPush(I));
    }
    REQUIRE(Buf.isFull());
    REQUIRE_FALSE(Buf.tryPush(99));

    for (int I = 0; I < 4; ++I) {
        auto V = Buf.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == I);
    }
    REQUIRE(Buf.isEmpty());
    REQUIRE_FALSE(Buf.tryPop().has_value());
}

TEST_CASE("MPSC: multi producer single consumer stress", "[concurrent_buffer][MPSC]") {
    constexpr usize NumProducers = 4;
    constexpr usize PerProducer  = 50'000;
    constexpr usize Total        = NumProducers * PerProducer;

    st_buffer<int, ERingBufferPolicy::MPSC> Buf(4096);

    std::vector<std::thread> Producers;
    Producers.reserve(NumProducers);
    for (usize P = 0; P < NumProducers; ++P) {
        Producers.emplace_back([&, P] {
            for (usize I = 0; I < PerProducer; ++I) {
                const int V = static_cast<int>(P * PerProducer + I);
                while (!Buf.tryPush(V)) {
                    std::this_thread::yield();
                }
            }
        });
    }

    std::vector<int> Got;
    Got.reserve(Total);
    while (Got.size() < Total) {
        if (auto V = Buf.tryPop()) {
            Got.push_back(*V);
        }
    }

    for (auto& Th : Producers) {
        Th.join();
    }

    std::sort(Got.begin(), Got.end());
    REQUIRE(Got.size() == Total);
    bool Complete = true;
    for (usize I = 0; I < Total; ++I) {
        if (Got[I] != static_cast<int>(I)) {
            Complete = false;
            break;
        }
    }
    REQUIRE(Complete);
    REQUIRE(Buf.isEmpty());
}

TEST_CASE("MPSC: throwing emplace keeps buffer usable", "[concurrent_buffer][MPSC]") {
    using Buf = concurrent_buffer<explosive, std::allocator<explosive>, ERingBufferPolicy::MPSC>;

    explosive::ShouldThrow = false;
    Buf B(8);

    REQUIRE(B.tryEmplace(1));

    explosive::ShouldThrow = true;
    REQUIRE_THROWS_AS(B.tryEmplace(), std::runtime_error);
    explosive::ShouldThrow = false;

    REQUIRE(B.tryEmplace(2)); // 抛出的构造未留下"已认领却未发布"的槽位, 缓冲区未卡死

    auto V = B.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(V->Value == 1);
    V = B.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(V->Value == 2);
    REQUIRE_FALSE(B.tryPop().has_value());
}

TEST_CASE("MPSC: clear resets slot flags (no phantom pops)", "[concurrent_buffer][MPSC]") {
    st_buffer<int, ERingBufferPolicy::MPSC> Buf(4);
    for (int I = 1; I <= 4; ++I) {
        REQUIRE(Buf.tryPush(I));
    }

    Buf.clear();
    REQUIRE(Buf.isEmpty());
    REQUIRE_FALSE(Buf.tryPop().has_value()); // 无幽灵元素

    REQUIRE(Buf.tryPush(42)); // 清理后可直接复用
    auto V = Buf.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(*V == 42);
}

// ---------------------------------------------------------------------------
// MPMC
// ---------------------------------------------------------------------------

TEST_CASE("MPMC: roundtrip and capacity limits", "[concurrent_buffer][MPMC]") {
    st_buffer<int, ERingBufferPolicy::MPMC> Buf(4);

    REQUIRE_FALSE(Buf.tryPop().has_value());
    for (int I = 0; I < 4; ++I) {
        REQUIRE(Buf.tryPush(I));
    }
    REQUIRE(Buf.isFull());
    REQUIRE_FALSE(Buf.tryPush(99));

    for (int I = 0; I < 4; ++I) {
        auto V = Buf.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == I);
    }
    REQUIRE(Buf.isEmpty());
    REQUIRE_FALSE(Buf.tryPop().has_value());
}

TEST_CASE("MPMC: multi producer multi consumer stress", "[concurrent_buffer][MPMC]") {
    constexpr usize NumProducers = 4;
    constexpr usize NumConsumers = 4;
    constexpr usize PerProducer  = 25'000;
    constexpr usize Total        = NumProducers * PerProducer;

    st_buffer<int, ERingBufferPolicy::MPMC> Buf(4096);
    std::atomic<usize> Collected {0};

    std::vector<std::thread> Threads;
    Threads.reserve(NumProducers + NumConsumers);
    for (usize P = 0; P < NumProducers; ++P) {
        Threads.emplace_back([&, P] {
            for (usize I = 0; I < PerProducer; ++I) {
                const int V = static_cast<int>(P * PerProducer + I);
                while (!Buf.tryPush(V)) {
                    std::this_thread::yield();
                }
            }
        });
    }

    std::vector<int> Got[NumConsumers];
    for (usize C = 0; C < NumConsumers; ++C) {
        Threads.emplace_back([&, C] {
            Got[C].reserve(Total / NumConsumers);
            while (Collected.load(std::memory_order_relaxed) < Total) {
                if (auto V = Buf.tryPop()) {
                    if (Collected.fetch_add(1, std::memory_order_relaxed) < Total) {
                        Got[C].push_back(*V);
                    }
                    // 计数已满时多余弹出合法(值已被取出), 直接丢弃
                }
            }
        });
    }

    for (auto& Th : Threads) {
        Th.join();
    }

    std::vector<int> All;
    for (auto& G : Got) {
        All.insert(All.end(), G.begin(), G.end());
    }
    REQUIRE(All.size() == Total);

    std::sort(All.begin(), All.end());
    bool Complete = true;
    for (usize I = 0; I < Total; ++I) {
        if (All[I] != static_cast<int>(I)) {
            Complete = false;
            break;
        }
    }
    REQUIRE(Complete);
    REQUIRE(Buf.isEmpty());
}

TEST_CASE("MPMC: throwing emplace keeps buffer usable", "[concurrent_buffer][MPMC]") {
    using Buf = concurrent_buffer<explosive, std::allocator<explosive>, ERingBufferPolicy::MPMC>;

    explosive::ShouldThrow = false;
    Buf B(8);

    REQUIRE(B.tryEmplace(1));

    explosive::ShouldThrow = true;
    REQUIRE_THROWS_AS(B.tryEmplace(), std::runtime_error);
    explosive::ShouldThrow = false;

    REQUIRE(B.tryEmplace(2));

    auto V = B.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(V->Value == 1);
    V = B.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(V->Value == 2);
    REQUIRE_FALSE(B.tryPop().has_value());
}

TEST_CASE("MPMC: clear restores slot sequences", "[concurrent_buffer][MPMC]") {
    st_buffer<int, ERingBufferPolicy::MPMC> Buf(4);
    for (int I = 1; I <= 4; ++I) {
        REQUIRE(Buf.tryPush(I));
    }

    Buf.clear();
    REQUIRE(Buf.isEmpty());
    REQUIRE_FALSE(Buf.tryPop().has_value());

    REQUIRE(Buf.tryPush(42)); // 序列号已复位, 可直接写入
    auto V = Buf.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(*V == 42);
}

TEST_CASE("MPMC: move semantics preserve elements", "[concurrent_buffer][MPMC]") {
    st_buffer<int, ERingBufferPolicy::MPMC> A(8);
    for (int I = 1; I <= 3; ++I) {
        REQUIRE(A.tryPush(I));
    }

    st_buffer<int, ERingBufferPolicy::MPMC> B(std::move(A));
    REQUIRE(B.getSize() == 3);
    for (int I = 1; I <= 3; ++I) {
        auto V = B.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == I);
    }
    REQUIRE(A.isEmpty());
    REQUIRE(A.getCapacity() == 0);
}

// ---------------------------------------------------------------------------
// 内存分配器接入
// ---------------------------------------------------------------------------

TEST_CASE("allocator: storage and element lifetime", "[concurrent_buffer][allocator]") {
    alloc_stats Stats;
    {
        concurrent_buffer<counted_type, tracking_allocator<counted_type>, ERingBufferPolicy::SingleThread>
            Buf(8, tracking_allocator<counted_type>(&Stats));

        REQUIRE(Stats.AllocCalls == 1);

        for (int I = 0; I < 8; ++I) {
            Buf.pushBack(counted_type(I));
        }
        REQUIRE(Stats.ConstructCalls == 8);

        Buf.pop_front();
        Buf.pop_front();
        REQUIRE(Stats.DestroyCalls == 2);

        Buf.clear();
        REQUIRE(Stats.DestroyCalls == 8);
        REQUIRE(Buf.isEmpty());
    }
    REQUIRE(Stats.DeallocCalls == 1);
    REQUIRE(Stats.AllocCalls == Stats.DeallocCalls);
    REQUIRE(Stats.LiveBytes == 0);
}

TEST_CASE("allocator: MPSC routes slot-state array through allocator", "[concurrent_buffer][allocator]") {
    alloc_stats Stats;
    {
        concurrent_buffer<int, tracking_allocator<int>, ERingBufferPolicy::MPSC>
            Buf(16, tracking_allocator<int>(&Stats));

        REQUIRE(Stats.AllocCalls == 2); // 主存储 + 槽位状态数组

        for (int I = 0; I < 16; ++I) {
            REQUIRE(Buf.tryPush(I));
        }
        REQUIRE_FALSE(Buf.tryPush(99)); // 满

        for (int I = 0; I < 16; ++I) {
            auto V = Buf.tryPop();
            REQUIRE(V.has_value());
            REQUIRE(*V == I);
        }
        REQUIRE_FALSE(Buf.tryPop().has_value());
    }
    REQUIRE(Stats.DeallocCalls == 2);
    REQUIRE(Stats.LiveBytes == 0);
}

TEST_CASE("allocator: MPMC routes slot-sequence array through allocator", "[concurrent_buffer][allocator]") {
    alloc_stats Stats;
    {
        concurrent_buffer<int, tracking_allocator<int>, ERingBufferPolicy::MPMC>
            Buf(16, tracking_allocator<int>(&Stats));

        REQUIRE(Stats.AllocCalls == 2); // 主存储 + 槽位序列号数组

        for (int I = 0; I < 16; ++I) {
            REQUIRE(Buf.tryPush(I));
        }
        for (int I = 0; I < 16; ++I) {
            auto V = Buf.tryPop();
            REQUIRE(V.has_value());
            REQUIRE(*V == I);
        }
    }
    REQUIRE(Stats.DeallocCalls == 2);
    REQUIRE(Stats.LiveBytes == 0);
}

TEST_CASE("allocator: failure to allocate raises bad_alloc", "[concurrent_buffer][allocator]") {
    REQUIRE_THROWS_AS((concurrent_buffer<int, null_allocator<int>, ERingBufferPolicy::SingleThread>(8)),
                      std::bad_alloc);
    REQUIRE_THROWS_AS((concurrent_buffer<int, null_allocator<int>, ERingBufferPolicy::MPMC>(8)),
                      std::bad_alloc);
}

TEST_CASE("allocator: aux array failure frees primary storage", "[concurrent_buffer][allocator]") {
    usize Calls = 0;
    REQUIRE_THROWS_AS((concurrent_buffer<int, fail_second_allocator<int>, ERingBufferPolicy::MPSC>(
                          8, fail_second_allocator<int>(&Calls))),
                      std::bad_alloc);
    REQUIRE(Calls == 2); // 主存储 + 槽位状态数组各一次
}

TEST_CASE("allocator: works with pebble memory allocator", "[concurrent_buffer][allocator]") {
    {
        concurrent_buffer<int, default_allocator<int>, ERingBufferPolicy::SingleThread> A(8);
        A.pushBack(1);
        REQUIRE(A.front() == 1);
    }
    {
        concurrent_buffer<int, default_allocator<int>, ERingBufferPolicy::SPSC> B(16);
        REQUIRE(B.tryPush(2));
        auto V = B.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == 2);
    }
    {
        concurrent_buffer<int, default_allocator<int>, ERingBufferPolicy::MPSC> C(16);
        REQUIRE(C.tryPush(3));
        auto V = C.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == 3);
    }
    {
        concurrent_buffer<int, default_allocator<int>, ERingBufferPolicy::MPMC> D(16);
        REQUIRE(D.tryPush(4));
        auto V = D.tryPop();
        REQUIRE(V.has_value());
        REQUIRE(*V == 4);
    }

    // pebble 分配器默认实例相互等价 → 移动构造不抛出
    concurrent_buffer<int, default_allocator<int>, ERingBufferPolicy::MPMC> E(16);
    REQUIRE(E.tryPush(5));
    concurrent_buffer<int, default_allocator<int>, ERingBufferPolicy::MPMC> F(std::move(E));
    auto V = F.tryPop();
    REQUIRE(V.has_value());
    REQUIRE(*V == 5);
}

// ---------------------------------------------------------------------------
// 移动语义与分配器传播
// ---------------------------------------------------------------------------

TEST_CASE("move: non-propagating unequal allocators are rejected", "[concurrent_buffer][move]") {
    using Buf = concurrent_buffer<int, stateful_allocator<int>, ERingBufferPolicy::SingleThread>;

    Buf A(4, stateful_allocator<int>(1));
    A.pushBack(7);

    // 移动构造: 分配器不相等 → logic_error, 源对象保持完好
    auto Make = [&] {
        return Buf(std::move(A));
    };
    REQUIRE_THROWS_AS(Make(), std::logic_error);
    REQUIRE(A.getSize() == 1);
    REQUIRE(A.front() == 7);

    // 移动赋值: 分配器不相等 → runtime_error, 目标对象仍可用, 源对象保持完好
    Buf C(4, stateful_allocator<int>(2));
    C.pushBack(3);
    REQUIRE_THROWS_AS(C = std::move(A), std::runtime_error);
    REQUIRE(A.getSize() == 1);
    REQUIRE(A.front() == 7);

    REQUIRE(C.isEmpty()); // 赋值失败前已清空自身元素(基本保证)
    C.pushBack(42);       // 存储未被破坏, 可继续使用
    REQUIRE(C.front() == 42);
}

TEST_CASE("move: equal allocators move successfully", "[concurrent_buffer][move]") {
    using Buf = concurrent_buffer<int, stateful_allocator<int>, ERingBufferPolicy::SingleThread>;

    // 移动构造(非传播): 新对象持有默认构造的分配器, 故源分配器须与默认实例相等
    Buf A(4, stateful_allocator<int>(0));
    A.pushBack(1);
    A.pushBack(2);

    Buf B(std::move(A));
    REQUIRE(B.getSize() == 2);
    REQUIRE(B.front() == 1);
    REQUIRE(A.getCapacity() == 0);

    // 移动赋值(非传播): 仅要求两个分配器相等(可为非默认状态)
    Buf D(4, stateful_allocator<int>(9));
    D.pushBack(5);

    Buf E(8, stateful_allocator<int>(9));
    E.pushBack(99);
    E = std::move(D);
    REQUIRE(E.getSize() == 1);
    REQUIRE(E.front() == 5);
    REQUIRE(D.getCapacity() == 0);
}

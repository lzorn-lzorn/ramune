//
// Created by Lzorn on 2026/12/31.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/utilities/stable_sequence.hpp>

#include <cstddef>
#include <deque>
#include <iterator>
#include <list>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using pebble::foundation::concurrent_object_pool;
using pebble::foundation::fixed_object_pool;
using pebble::foundation::stable_sequence;

namespace {

// 迭代器类别与值类型(编译期约束)
static_assert(std::bidirectional_iterator<stable_sequence<int>::iterator>);
static_assert(std::bidirectional_iterator<stable_sequence<int>::const_iterator>);
static_assert(std::same_as<std::iter_value_t<stable_sequence<int>::iterator>, int>);
static_assert(std::same_as<std::iter_reference_t<stable_sequence<int>::const_iterator>,
                           const int &>);

// 构造抛异常的值类型: 用于验证 emplaceBack 的强异常保证(槽位回滚).
// 注意: 容器增长会内部搬移旧槽位, 故不能用"第 N 次拷贝"计数,
//       改为"从被标记来源拷贝时抛异常".
struct throwing_value {
    i32 V;
    bool Poison = false;

    explicit throwing_value(i32 InV)
        : V(InV) {
    }

    throwing_value(throwing_value const &Other)
        : V(Other.V), Poison(Other.Poison) {
        if (Other.Poison) {
            throw std::runtime_error("boom");
        }
    }
};

// 非传播、带身份的比较分配器: 用于验证 swap 的分配器校验.
template<typename Ty>
struct stateful_allocator {
    using value_type = Ty;

    using propagate_on_container_swap            = std::false_type;
    using propagate_on_container_copy_assignment = std::false_type;
    using propagate_on_container_move_assignment = std::false_type;
    using is_always_equal                        = std::false_type;

    i32 Id = 0;

    stateful_allocator() = default;

    explicit stateful_allocator(i32 InId)
        : Id(InId) {
    }

    template<typename Ut>
    stateful_allocator(stateful_allocator<Ut> const &Other)
        : Id(Other.Id) {
    }

    Ty *allocate(usize N) {
        return std::allocator<Ty>{}.allocate(N);
    }

    void deallocate(Ty *Ptr, usize N) {
        std::allocator<Ty>{}.deallocate(Ptr, N);
    }

    friend bool operator==(stateful_allocator const &Lhs, stateful_allocator const &Rhs) {
        return Lhs.Id == Rhs.Id;
    }

    friend bool operator!=(stateful_allocator const &Lhs, stateful_allocator const &Rhs) {
        return Lhs.Id != Rhs.Id;
    }
};

TEST_CASE("stable_sequence: 构造与元素访问") {
    stable_sequence<int> Pool{1, 2, 3};
    REQUIRE(Pool.size() == 3);
    REQUIRE_FALSE(Pool.empty());
    REQUIRE(Pool[0] == 1);
    REQUIRE(Pool.at(2) == 3);
    REQUIRE(Pool.front() == 1);
    REQUIRE(Pool.back() == 3);

    // 区间构造
    std::vector<int> Src{4, 5, 6};
    stable_sequence<int> FromRange(Src.begin(), Src.end());
    REQUIRE(FromRange.size() == 3);
    REQUIRE(FromRange[2] == 6);

    // 默认插入构造
    stable_sequence<int> Defaulted(3);
    REQUIRE(Defaulted.size() == 3);
    REQUIRE(Defaulted[1] == 0);

    // 越界与空池访问
    REQUIRE_THROWS_AS(Pool[3], std::out_of_range);
    REQUIRE_THROWS_AS(Pool.at(3), std::out_of_range);
    stable_sequence<int> Empty;
    REQUIRE_THROWS_AS(Empty.front(), std::out_of_range);
    REQUIRE_THROWS_AS(Empty.back(), std::out_of_range);
    REQUIRE(Empty.begin() == Empty.end());
}

TEST_CASE("stable_sequence: 句柄稳定与空洞跳过") {
    stable_sequence<int> Pool;
    auto ItA = Pool.append(1);
    auto ItB = Pool.append(2);
    auto ItC = Pool.append(3);
    REQUIRE(Pool.capacity() == 3);

    Pool.erase(ItB); // 墓碑删除, O(1) 不搬移
    REQUIRE(Pool.size() == 2);
    REQUIRE(*ItC == 3);                    // 后续元素迭代器仍有效
    REQUIRE(Pool.getSlotIndex(ItC) == 2);  // 物理下标不变

    // 迭代跳过空洞
    std::vector<int> Seen;
    for (int V : Pool) {
        Seen.push_back(V);
    }
    REQUIRE(Seen == std::vector<int>{1, 3});

    // 逆序迭代
    std::vector<int> Reversed;
    for (auto It = Pool.rbegin(); It != Pool.rend(); ++It) {
        Reversed.push_back(*It);
    }
    REQUIRE(Reversed == std::vector<int>{3, 1});

    // 空洞 LIFO 复用: 下一个 append 落在刚释放的槽位
    auto ItD = Pool.append(4);
    REQUIRE(Pool.getSlotIndex(ItD) == 1);
    REQUIRE(*ItD == 4);
}

TEST_CASE("stable_sequence: 迭代器失效校验") {
    stable_sequence<int> Pool;
    Pool.append(5);

    // end() / 空闲槽位 / 其它池的迭代器均拒绝
    REQUIRE_THROWS_AS(Pool.erase(Pool.end()), std::out_of_range);
    auto It = Pool.begin();
    Pool.erase(It);
    REQUIRE_THROWS_AS(Pool.erase(Pool.begin()), std::out_of_range);

    stable_sequence<int> Other;
    Other.append(9);
    REQUIRE_THROWS_AS(Pool.erase(Other.begin()), std::out_of_range);

    // 区间删除: 跨池与倒置区间
    stable_sequence<int> A;
    A.append(1);
    A.append(2);
    REQUIRE_THROWS_AS(A.erase(Other.begin(), A.end()), std::out_of_range);
    REQUIRE_THROWS_AS(A.erase(A.end(), A.begin()), std::out_of_range);
    REQUIRE(A.size() == 2);
    A.erase(A.begin(), A.end()); // 合法区间
    REQUIRE(A.empty());

    // getIterator 校验
    stable_sequence<int> B;
    B.append(7);
    REQUIRE_THROWS_AS(B.getIterator(100), std::out_of_range);
    auto SlotIt = B.begin();
    REQUIRE(B.getIterator(B.getSlotIndex(SlotIt)) == SlotIt);
    B.erase(SlotIt);
    REQUIRE_THROWS_AS(B.getIterator(0), std::out_of_range);
}

TEST_CASE("stable_sequence: fill 空闲不足抛 length_error") {
    stable_sequence<int> Pool;
    Pool.reserve(2);
    REQUIRE(Pool.capacity() == 2);

    REQUIRE_THROWS_AS(Pool.fill(3, 7), std::length_error);
    REQUIRE(Pool.size() == 2); // 已刷入部分保留
    REQUIRE(Pool.capacity() == 2);

    std::vector<int> Src{8, 9};
    REQUIRE_THROWS_AS(Pool.fill(Src.begin(), Src.end()), std::length_error); // 已满, 无增长
    REQUIRE(Pool.size() == 2);
}

TEST_CASE("stable_sequence: emplaceBack 构造抛异常时槽位回滚") {
    stable_sequence<throwing_value> Pool;
    Pool.append(throwing_value(10));
    Pool.append(throwing_value(20));
    REQUIRE(Pool.size() == 2);
    REQUIRE(Pool.capacity() == 2);

    throwing_value Poisoned(30);
    Poisoned.Poison = true;
    REQUIRE_THROWS_AS(Pool.append(Poisoned), std::runtime_error);
    REQUIRE(Pool.size() == 2);
    REQUIRE(Pool.capacity() == 3); // 槽位已增长, 但已退回空闲链表

    Pool.append(throwing_value(40)); // 复用空闲槽位, 不再增长
    REQUIRE(Pool.size() == 3);
    REQUIRE(Pool.capacity() == 3);
    REQUIRE(Pool[2].V == 40);
}

TEST_CASE("stable_sequence: reserve/clear/resize/assign/shrink") {
    stable_sequence<int> Pool;
    Pool.reserve(10);
    REQUIRE(Pool.capacity() == 10);
    REQUIRE(Pool.getFreeCount() == 10);

    Pool.append(1);
    Pool.append(2);
    Pool.append(3);
    REQUIRE(Pool.capacity() == 10); // 复用空闲槽位, 不增长

    Pool.resize(5, 9);
    REQUIRE(Pool.size() == 5);
    REQUIRE(Pool[4] == 9);
    Pool.resize(1);
    REQUIRE(Pool.size() == 1);

    Pool.assign(2, 7);
    REQUIRE(Pool.size() == 2);
    REQUIRE(Pool[1] == 7);
    std::vector<int> Src{4, 5, 6};
    Pool.assign(Src.begin(), Src.end());
    REQUIRE(Pool.size() == 3);
    REQUIRE(Pool[2] == 6);

    Pool.clear(); // 保留容量
    REQUIRE(Pool.empty());
    REQUIRE(Pool.capacity() >= 3);
    Pool.append(1);
    REQUIRE(Pool.size() == 1);

    Pool.shrink(); // 压实并丢弃空闲槽位
    REQUIRE(Pool.capacity() == 1);
    REQUIRE(Pool.getFreeCount() == 0);
    REQUIRE(Pool[0] == 1);
}

TEST_CASE("stable_sequence: 拷贝/移动/比较") {
    stable_sequence<int> A{1, 2, 3};
    auto B = A; // 拷贝构造
    REQUIRE(B == A);

    auto C = std::move(A); // 移动构造
    REQUIRE(A.empty());
    REQUIRE(C.size() == 3);

    stable_sequence<int> D;
    D = C; // 拷贝赋值
    REQUIRE(D == C);

    stable_sequence<int> E;
    E = std::move(C); // 移动赋值
    REQUIRE(E.size() == 3);
    REQUIRE(C.empty());

    stable_sequence<int> X{1, 2};
    stable_sequence<int> Y{1, 3};
    REQUIRE(X < Y);
    REQUIRE(Y > X);
    REQUIRE(X <= Y);
    REQUIRE(Y >= X);
    REQUIRE(X != Y);

    D.swap(E);
    REQUIRE(D.size() == 3);
    REQUIRE(E.size() == 3);
    swap(D, E); // ADL 自由函数
    REQUIRE(D.size() == 3);
}

TEST_CASE("stable_sequence: swap 分配器不相等且不传播抛 logic_error") {
    stable_sequence<int, stateful_allocator<int>> A{stateful_allocator<int>(1)};
    stable_sequence<int, stateful_allocator<int>> B{stateful_allocator<int>(2)};
    A.append(1);
    B.append(2);
    REQUIRE_THROWS_AS(A.swap(B), std::logic_error);
    REQUIRE(A.size() == 1);

    // 相等分配器可正常交换
    stable_sequence<int, stateful_allocator<int>> C{stateful_allocator<int>(1)};
    C.append(3);
    A.swap(C);
    REQUIRE(A.size() == 1);
    REQUIRE(C.size() == 1);
}

TEST_CASE("stable_sequence: std::list 节点型存储") {
    stable_sequence<std::string, std::allocator<std::string>, std::list> Pool;
    auto ItA = Pool.append("a");
    auto ItB = Pool.append("b");
    REQUIRE(Pool.size() == 2);

    Pool.erase(ItA);
    REQUIRE(Pool.size() == 1);
    REQUIRE(*ItB == "b"); // 节点迭代器稳定

    Pool.append("c"); // LIFO 复用节点 A: 迭代顺序按物理节点位置
    std::vector<std::string> Seen;
    for (std::string const &S : Pool) {
        Seen.push_back(S);
    }
    REQUIRE(Seen == std::vector<std::string>{"c", "b"});

    REQUIRE_THROWS_AS(Pool.erase(Pool.end()), std::out_of_range);

    // 节点型存储的 reserve/fill/shrink
    Pool.reserve(4);
    REQUIRE(Pool.capacity() == 4);
    REQUIRE(Pool.fill(2, std::string("z")) == 2);
    REQUIRE(Pool.size() == 4);

    Pool.clear();
    REQUIRE(Pool.empty());
    Pool.shrink();
    REQUIRE(Pool.capacity() == 0);
}

TEST_CASE("stable_sequence: std::deque 随机访问存储") {
    stable_sequence<int, std::allocator<int>, std::deque> Pool;
    Pool.append(1);
    Pool.append(2);
    Pool.erase(Pool.begin()); // 槽位 0 进入空闲链表
    Pool.append(3);           // LIFO 复用槽位 0
    REQUIRE(Pool.size() == 2);
    REQUIRE(Pool[0] == 3);
    REQUIRE(Pool[1] == 2);
}

TEST_CASE("fixed_object_pool: 定容与满时异常") {
    fixed_object_pool<int, 3> Pool;
    REQUIRE(Pool.capacity() == 3);
    REQUIRE_FALSE(Pool.isFull());

    Pool.append(1);
    Pool.append(2);
    Pool.append(3);
    REQUIRE(Pool.isFull());
    REQUIRE(Pool.size() == 3);

    REQUIRE_THROWS_AS(Pool.append(4), std::length_error);
    REQUIRE_THROWS_AS(Pool.emplaceBack(), std::length_error);
    REQUIRE_THROWS_AS(Pool.fill(1, 0), std::length_error);
    REQUIRE(Pool.size() == 3);

    auto It = Pool.begin();
    Pool.erase(It);
    REQUIRE_FALSE(Pool.isFull());
    REQUIRE(Pool.getFreeCount() == 1);

    // 句柄稳定: 删除其它槽位不影响尾部元素
    auto ItLast = --Pool.end();
    int const *LastPtr = &*ItLast;
    Pool.erase(Pool.begin());
    REQUIRE(&*ItLast == LastPtr);

    Pool.clear();
    REQUIRE(Pool.empty());
    REQUIRE(Pool.getFreeCount() == 3);
}

TEST_CASE("fixed_object_pool: 非平凡类型与越界访问") {
    fixed_object_pool<std::string, 2> Pool;
    Pool.emplaceBack(3, 'x');
    REQUIRE(*Pool.begin() == "xxx");
    Pool.emplaceBack("y");
    REQUIRE(Pool.size() == 2);
    REQUIRE_THROWS_AS(Pool.emplaceBack("z"), std::length_error);

    REQUIRE_THROWS_AS(Pool[2], std::out_of_range);
    REQUIRE_THROWS_AS(Pool.getIterator(5), std::out_of_range);

    Pool.popBack();
    REQUIRE(Pool.size() == 1);
    Pool.clear();
    REQUIRE(Pool.empty());
    REQUIRE(Pool.getFreeCount() == 2);
}

TEST_CASE("concurrent_object_pool: 基本并发池") {
    concurrent_object_pool<int, 2> Pool;
    auto S0 = Pool.emplace(1);
    auto S1 = Pool.emplace(2);
    REQUIRE(Pool.isFull());
    REQUIRE(Pool.emplace(3) == concurrent_object_pool<int, 2>::NoSlot);

    REQUIRE(*Pool.get(S0) == 1);
    REQUIRE(*Pool.get(S1) == 2);

    Pool.release(S0);
    REQUIRE(Pool.getFreeCount() == 1);

    auto S2 = Pool.emplace(3);
    REQUIRE(S2 != concurrent_object_pool<int, 2>::NoSlot);
    REQUIRE(*Pool.get(S2) == 3);
    REQUIRE(Pool.size() == 2);
}

} // namespace

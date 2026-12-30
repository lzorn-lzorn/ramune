//
// Created by Lzorn on 2026/12/30.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/containers/inlined_array.hpp>

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <memory>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using pebble::foundation::inlined_array;

namespace {

// 构造/析构计数, 用于泄漏与双重析构检测
struct Tracker {
    inline static i32 GConstructed = 0;
    inline static i32 GDestroyed   = 0;

    i32 Value = 0;

    explicit Tracker(i32 V = 0) : Value(V) { ++GConstructed; }
    Tracker(const Tracker& Other) : Value(Other.Value) { ++GConstructed; }
    Tracker(Tracker&& Other) noexcept : Value(Other.Value) { Other.Value = -1; ++GConstructed; }
    Tracker& operator=(const Tracker& Other) { Value = Other.Value; return *this; }
    Tracker& operator=(Tracker&& Other) noexcept { Value = Other.Value; Other.Value = -1; return *this; }
    ~Tracker() { ++GDestroyed; }

    bool operator==(const Tracker& Other) const { return Value == Other.Value; }
};

// 拷贝/移动受预算限制的类型: 预算耗尽即抛, 用于异常安全回滚验证
struct ThrowingCopy {
    inline static usize GCopyBudget = 0;
    inline static i32   GAlive      = 0;

    i32 Value = 0;

    ThrowingCopy() : Value(0) { ++GAlive; }
    explicit ThrowingCopy(i32 V) : Value(V) { ++GAlive; }
    ThrowingCopy(const ThrowingCopy& Other) : Value(Other.Value) {
        if (GCopyBudget == 0) { throw std::runtime_error("copy budget exhausted"); }
        --GCopyBudget;
        ++GAlive;
    }
    ThrowingCopy(ThrowingCopy&& Other) : Value(Other.Value) {
        Other.Value = -1;
        if (GCopyBudget == 0) { throw std::runtime_error("move budget exhausted"); }
        --GCopyBudget;
        ++GAlive;
    }
    ThrowingCopy& operator=(const ThrowingCopy& Other) { Value = Other.Value; return *this; }
    ThrowingCopy& operator=(ThrowingCopy&& Other) noexcept { Value = Other.Value; Other.Value = -1; return *this; }
    ~ThrowingCopy() { --GAlive; }
};

// 有状态分配器: 共享分配/释放计数, 用 Id 区分实例
template <typename T>
struct TestAlloc {
    using value_type = T;

    usize* PAllocCount   = nullptr;
    usize* PDeallocCount = nullptr;
    i32    Id            = 0;

    TestAlloc() = default;
    explicit TestAlloc(i32 InId, usize* InAllocCount, usize* InDeallocCount) noexcept
        : PAllocCount(InAllocCount), PDeallocCount(InDeallocCount), Id(InId) {
    }
    template <typename U>
    TestAlloc(const TestAlloc<U>& Other) noexcept
        : PAllocCount(Other.PAllocCount), PDeallocCount(Other.PDeallocCount), Id(Other.Id) {
    }

    T* allocate(std::size_t N) {
        if (PAllocCount) { ++*PAllocCount; }
        return std::allocator<T>{}.allocate(N);
    }
    void deallocate(T* Ptr, std::size_t N) noexcept {
        if (PDeallocCount) { ++*PDeallocCount; }
        std::allocator<T>{}.deallocate(Ptr, N);
    }

    bool operator==(const TestAlloc& Other) const noexcept { return Id == Other.Id; }
    bool operator!=(const TestAlloc& Other) const noexcept { return Id != Other.Id; }
};

} // namespace

// ===========================================================================
// 构造
// ===========================================================================
TEST_CASE("inlined_array: 各种构造", "[inlined_array][ctor]") {
    SECTION("默认构造(内联)") {
        inlined_array<i32, 8> A;
        REQUIRE(A.empty());
        REQUIRE(A.size() == 0);
        REQUIRE(A.capacity() == 8);
        REQUIRE(A.isInlined());
        REQUIRE(A.InlineCapacity == 8);
    }

    SECTION("默认构造(零内联)") {
        inlined_array<i32, 0> A;
        REQUIRE(A.empty());
        REQUIRE(A.capacity() == 0);
        REQUIRE(A.isInlined()); // 0 内联也算"内联"(无堆分配)
    }

    SECTION("仅分配器构造") {
        inlined_array<i32, 4> A(std::allocator<i32>{});
        REQUIRE(A.empty());
        REQUIRE(A.capacity() == 4);
    }

    SECTION("指定大小(默认值)") {
        inlined_array<i32, 4> A(3);
        REQUIRE(A.size() == 3);
        REQUIRE(A.capacity() == 4);
        REQUIRE(A.isInlined());
        REQUIRE(A[2] == 0);
    }

    SECTION("指定大小(填充值)") {
        inlined_array<std::string, 4> A(3, "abc");
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == "abc");
        A = inlined_array<std::string, 4>(5, "x"); // 超出内联 → 堆
        REQUIRE(A.size() == 5);
        REQUIRE(A[4] == "x");
        REQUIRE_FALSE(A.isInlined());
    }

    SECTION("迭代器范围") {
        std::vector<i32> V{1, 2, 3, 4};
        inlined_array<i32, 8> A(V.begin(), V.end());
        REQUIRE(A.size() == 4);
        REQUIRE(A[3] == 4);
        REQUIRE(A.isInlined());
    }

    SECTION("initializer_list") {
        inlined_array<i32, 4> A{7, 8, 9};
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == 9);
    }

    SECTION("from_range(forward + sized)") {
        std::vector<i32> V{1, 2, 3, 4};
        inlined_array<i32, 4> A(std::from_range, V);
        REQUIRE(A.size() == 4);
        REQUIRE(A[3] == 4);
    }

    SECTION("from_range(input range)") {
        std::istringstream Stream("5 6 7");
        inlined_array<i32, 4> A(std::from_range, std::ranges::istream_view<i32>(Stream));
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == 7);
    }

    SECTION("CTAD(from_range)") {
        std::vector<i32> V{1, 2, 3};
        inlined_array A(std::from_range, V); // 推导为 inlined_array<int>(零内联)
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == 3);
    }

    SECTION("拷贝构造(深拷贝)") {
        inlined_array<i32, 4> A{1, 2, 3};
        inlined_array<i32, 4> B(A);
        REQUIRE(B.size() == 3);
        REQUIRE(B.isInlined());
        B[0] = 99;
        REQUIRE(A[0] == 1);
        REQUIRE(B[0] == 99);
    }

    SECTION("拷贝构造(源在堆上)") {
        inlined_array<i32, 4> A{1, 2, 3, 4, 5};
        REQUIRE_FALSE(A.isInlined());
        inlined_array<i32, 4> B(A);
        REQUIRE(B.size() == 5);
        REQUIRE(B[4] == 5);
        B[0] = 99;
        REQUIRE(A[0] == 1);
    }

    SECTION("拷贝构造 + 分配器") {
        inlined_array<i32, 4> A{1, 2, 3};
        inlined_array<i32, 4> B(A, std::allocator<i32>{});
        REQUIRE(B.size() == 3);
    }

    SECTION("移动构造(内联源)") {
        inlined_array<i32, 4> A{1, 2, 3};
        inlined_array<i32, 4> B(std::move(A));
        REQUIRE(B.size() == 3);
        REQUIRE(B[2] == 3);
        REQUIRE(A.empty());
    }

    SECTION("移动构造(堆源 → 偷取)") {
        inlined_array<i32, 4> A{1, 2, 3, 4, 5};
        REQUIRE_FALSE(A.isInlined());
        inlined_array<i32, 4> B(std::move(A));
        REQUIRE(B.size() == 5);
        REQUIRE(B[4] == 5);
        REQUIRE_FALSE(B.isInlined());
        REQUIRE(A.empty());
        REQUIRE(A.isInlined()); // 源重置回内联空状态
    }

    SECTION("移动构造 + 不相等分配器(逐个移动)") {
        usize AllocCount   = 0;
        usize DeallocCount = 0;
        using ArrayType = inlined_array<i32, 4, TestAlloc<i32>>;
        {
            ArrayType A(TestAlloc<i32>{1, &AllocCount, &DeallocCount});
            for (i32 I = 0; I < 10; ++I) {
                A.append(I);
            }
            ArrayType B(std::move(A), TestAlloc<i32>{2, &AllocCount, &DeallocCount});
            REQUIRE(B.size() == 10);
            REQUIRE(B[9] == 9);
            REQUIRE(A.empty());
        }
        REQUIRE(AllocCount == DeallocCount);
    }
}

// ===========================================================================
// 容量与内联切换
// ===========================================================================
TEST_CASE("inlined_array: 容量与内联切换", "[inlined_array][capacity]") {
    SECTION("内联容量内不分配") {
        inlined_array<i32, 4> A;
        for (i32 I = 0; I < 4; ++I) {
            A.append(I);
        }
        REQUIRE(A.size() == 4);
        REQUIRE(A.isInlined());
        REQUIRE(A.capacity() == 4);
    }

    SECTION("超出内联自动切堆(2N+1 增长)") {
        inlined_array<i32, 4> A;
        for (i32 I = 0; I < 4; ++I) {
            A.append(I);
        }
        A.append(4);
        REQUIRE_FALSE(A.isInlined());
        REQUIRE(A.capacity() == 9); // 2*4+1
        for (i32 I = 0; I < 5; ++I) {
            REQUIRE(A[static_cast<usize>(I)] == I);
        }
    }

    SECTION("reserve") {
        inlined_array<i32, 4> A{1, 2};
        A.reserve(4); // 内联容量内: 无操作
        REQUIRE(A.isInlined());
        REQUIRE(A.capacity() == 4);
        A.reserve(20);
        REQUIRE_FALSE(A.isInlined());
        REQUIRE(A.capacity() == 20);
        REQUIRE(A.size() == 2);
        REQUIRE(A[1] == 2);
    }

    SECTION("shrink: 迁回内联") {
        inlined_array<i32, 4> A{1, 2, 3, 4, 5};
        REQUIRE_FALSE(A.isInlined());
        A.pop();
        A.shrink(); // size == 4 ≤ 内联容量
        REQUIRE(A.isInlined());
        REQUIRE(A.capacity() == 4);
        REQUIRE(A.size() == 4);
        REQUIRE(A[3] == 4);
    }

    SECTION("shrink: 堆收缩到恰好大小") {
        inlined_array<i32, 4> A;
        A.reserve(40);
        for (i32 I = 0; I < 10; ++I) {
            A.append(I);
        }
        A.shrink(); // size 10 > 4 → 收缩堆到 10
        REQUIRE_FALSE(A.isInlined());
        REQUIRE(A.capacity() == 10);
        REQUIRE(A.size() == 10);
    }

    SECTION("max_size / getCapacityInBytes") {
        inlined_array<i32, 4> A;
        REQUIRE(A.max_size() > 0);
        REQUIRE(A.getCapacityInBytes() == 4 * sizeof(i32));
        A.reserve(100);
        REQUIRE(A.getCapacityInBytes() == 100 * sizeof(i32));
    }

    SECTION("移动后空表可继续使用") {
        inlined_array<i32, 4> A{1, 2, 3, 4, 5};
        inlined_array<i32, 4> B(std::move(A));
        A.append(42);
        REQUIRE(A.size() == 1);
        REQUIRE(A[0] == 42);
        REQUIRE(A.isInlined());
    }
}

// ===========================================================================
// 元素访问
// ===========================================================================
TEST_CASE("inlined_array: 元素访问", "[inlined_array][access]") {
    inlined_array<i32, 4> A{10, 20, 30};

    SECTION("operator[]") {
        REQUIRE(A[0] == 10);
        A[1] = 99;
        REQUIRE(A[1] == 99);
    }

    SECTION("at") {
        REQUIRE(A.at(0) == 10);
        REQUIRE_THROWS_AS(A.at(3), std::out_of_range);
    }

    SECTION("at 异常消息含位置信息") {
        bool Threw = false;
        try {
            (void)A.at(5);
        } catch (const std::out_of_range& E) {
            Threw = true;
            CHECK(std::string_view(E.what()).find("inlined_array::at") != std::string_view::npos);
        }
        REQUIRE(Threw);
    }

    SECTION("front/back/data") {
        REQUIRE(A.front() == 10);
        REQUIRE(A.back() == 30);
        REQUIRE(A.data() != nullptr);
        REQUIRE(*A.data() == 10);
    }

    SECTION("const 版本") {
        const inlined_array<i32, 4>& ConstRef = A;
        REQUIRE(ConstRef.at(1) == 20);
        REQUIRE(ConstRef.front() == 10);
        REQUIRE(*ConstRef.cbegin() == 10);
        static_assert(std::is_same_v<decltype(ConstRef.data()), const i32*>);
    }
}

// ===========================================================================
// append / pop / emplace / clear
// ===========================================================================
TEST_CASE("inlined_array: 修改器基础", "[inlined_array][modify]") {
    SECTION("append 拷贝/移动") {
        inlined_array<std::string, 4> A;
        std::string S = "hello";
        A.append(S);
        A.append(std::string("world"));
        REQUIRE(A.size() == 2);
        REQUIRE(A[1] == "world");
        REQUIRE(S == "hello");
    }

    SECTION("emplace") {
        inlined_array<std::string, 4> A;
        A.emplace(3, 'a');
        A.emplace("bb");
        REQUIRE(A.size() == 2);
        REQUIRE(A[0] == "aaa");
    }

    SECTION("pop") {
        inlined_array<i32, 4> A{1, 2, 3};
        A.pop();
        REQUIRE(A.size() == 2);
        REQUIRE(A.back() == 2);
    }

    SECTION("clear(保留存储)") {
        inlined_array<i32, 4> A{1, 2, 3, 4, 5};
        REQUIRE_FALSE(A.isInlined());
        A.clear();
        REQUIRE(A.empty());
        REQUIRE_FALSE(A.isInlined()); // clear 不释放堆
    }

    SECTION("append 填充/迭代器/范围") {
        inlined_array<i32, 8> A{1};
        A.append(2, 7);
        REQUIRE(A == inlined_array<i32, 8>{1, 7, 7});
        std::vector<i32> V{8, 9};
        A.append(V.begin(), V.end());
        REQUIRE(A == inlined_array<i32, 8>{1, 7, 7, 8, 9});
        A.append({10});
        REQUIRE(A.size() == 6);
        REQUIRE(A[5] == 10);
        A.append(V);
        REQUIRE(A.size() == 8);
        REQUIRE(A[7] == 9);
    }

    SECTION("prepend 系列") {
        inlined_array<i32, 8> A{3, 4};
        A.prepend(2);
        REQUIRE(A == inlined_array<i32, 8>{2, 3, 4});
        A.prepend(std::vector<i32>{0, 1});
        REQUIRE(A == inlined_array<i32, 8>{0, 1, 2, 3, 4});
        A.prepend({-1});
        REQUIRE(A.front() == -1);
    }

    SECTION("assign 范围") {
        inlined_array<i32, 8> A{9, 9, 9};
        A.assign(std::vector<i32>{1, 2, 3});
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3});
    }
}

// ===========================================================================
// insert
// ===========================================================================
TEST_CASE("inlined_array: insert", "[inlined_array][insert]") {
    SECTION("单元素(内联路径, 头/中/尾)") {
        inlined_array<i32, 8> A{1, 2, 4, 5};
        A.insert(A.begin(), 0);
        A.insert(A.begin() + 3, 3);
        A.insert(A.end(), 6);
        REQUIRE(A == inlined_array<i32, 8>{0, 1, 2, 3, 4, 5, 6});
        REQUIRE(A.isInlined());
    }

    SECTION("单元素(触发切堆)") {
        inlined_array<i32, 4> A{1, 2, 3, 4};
        A.insert(A.begin() + 1, 99);
        REQUIRE_FALSE(A.isInlined());
        REQUIRE(A.size() == 5);
        REQUIRE(A[1] == 99);
        REQUIRE(A[4] == 4);
    }

    SECTION("单元素(右值)") {
        inlined_array<std::string, 4> A{"a", "c"};
        std::string S = "b";
        A.insert(A.begin() + 1, std::move(S));
        REQUIRE(A.size() == 3);
        REQUIRE(A[1] == "b");
    }

    SECTION("填充(内联路径)") {
        inlined_array<i32, 8> A{1, 2, 5};
        A.insert(A.begin() + 2, 2, 9);
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 9, 9, 5});
        REQUIRE(A.isInlined());
    }

    SECTION("填充(触发切堆)") {
        inlined_array<i32, 4> A{1, 4};
        A.insert(A.begin() + 1, 5, 7);
        REQUIRE_FALSE(A.isInlined());
        REQUIRE(A.size() == 7);
        REQUIRE(A[1] == 7);
        REQUIRE(A[5] == 7);
        REQUIRE(A[6] == 4);
    }

    SECTION("范围(forward, 内联路径)") {
        inlined_array<i32, 8> A{1, 4};
        std::vector<i32> V{2, 3};
        A.insert(A.begin() + 1, V.begin(), V.end());
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3, 4});
    }

    SECTION("范围(forward, 触发切堆)") {
        inlined_array<i32, 4> A{1, 4};
        std::vector<i32> V{2, 3, 5};
        A.insert(A.begin() + 1, V.begin(), V.end());
        REQUIRE(A == inlined_array<i32, 4>{1, 2, 3, 5, 4});
        REQUIRE_FALSE(A.isInlined());
    }

    SECTION("initializer_list") {
        inlined_array<i32, 8> A{1, 4};
        A.insert(A.begin() + 1, {2, 3});
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3, 4});
    }

    SECTION("返回迭代器") {
        inlined_array<i32, 8> A{1, 3};
        auto It = A.insert(A.begin() + 1, 2);
        REQUIRE(*It == 2);
        REQUIRE(It - A.begin() == 1);
    }
}

// ===========================================================================
// erase
// ===========================================================================
TEST_CASE("inlined_array: erase", "[inlined_array][erase]") {
    SECTION("单元素") {
        inlined_array<i32, 4> A{1, 2, 3, 4};
        auto It = A.erase(A.begin() + 1);
        REQUIRE(A == inlined_array<i32, 4>{1, 3, 4});
        REQUIRE(*It == 3);
    }

    SECTION("范围") {
        inlined_array<i32, 8> A{1, 2, 3, 4, 5};
        auto It = A.erase(A.begin() + 1, A.begin() + 3);
        REQUIRE(A == inlined_array<i32, 8>{1, 4, 5});
        REQUIRE(*It == 4);
    }

    SECTION("空范围 / 删光") {
        inlined_array<i32, 4> A{1, 2, 3};
        auto It = A.erase(A.begin() + 1, A.begin() + 1);
        REQUIRE(A.size() == 3);
        REQUIRE(It - A.begin() == 1);
        A.erase(A.begin(), A.end());
        REQUIRE(A.empty());
    }
}

// ===========================================================================
// resize / assign
// ===========================================================================
TEST_CASE("inlined_array: resize/assign", "[inlined_array][resize_assign]") {
    SECTION("resize 扩大(默认值, 内联/切堆)") {
        inlined_array<std::string, 4> A{"a"};
        A.resize(3);
        REQUIRE(A.size() == 3);
        REQUIRE(A.isInlined());
        REQUIRE(A[2].empty());
        A.resize(6);
        REQUIRE_FALSE(A.isInlined());
        REQUIRE(A.size() == 6);
        REQUIRE(A[5].empty());
    }

    SECTION("resize 扩大(填充值)") {
        inlined_array<i32, 4> A{1};
        A.resize(3, 7);
        REQUIRE(A == inlined_array<i32, 4>{1, 7, 7});
        A.resize(6, 8);
        REQUIRE(A.size() == 6);
        REQUIRE(A[5] == 8);
        REQUIRE_FALSE(A.isInlined());
    }

    SECTION("resize 缩小") {
        inlined_array<i32, 8> A{1, 2, 3, 4, 5};
        A.resize(2);
        REQUIRE(A.size() == 2);
        REQUIRE(A[1] == 2);
        A.resize(0);
        REQUIRE(A.empty());
    }

    SECTION("assign 填充") {
        inlined_array<std::string, 4> A;
        A.assign(3, "x");
        REQUIRE(A.size() == 3);
        REQUIRE(A.isInlined());
        A.assign(5, "y");
        REQUIRE(A.size() == 5);
        REQUIRE_FALSE(A.isInlined());
        A.assign(1, "z");
        REQUIRE(A.size() == 1);
        REQUIRE(A[0] == "z");
    }

    SECTION("assign 范围 / IL") {
        inlined_array<i32, 8> A{9, 9, 9};
        std::vector<i32> V{1, 2};
        A.assign(V.begin(), V.end());
        REQUIRE(A == inlined_array<i32, 8>{1, 2});
        A.assign({3, 4, 5});
        REQUIRE(A == inlined_array<i32, 8>{3, 4, 5});
    }

    SECTION("assign(input iterator)") {
        inlined_array<i32, 8> A{9, 9, 9};
        std::istringstream Stream("1 2 3");
        A.assign(std::istream_iterator<i32>(Stream), std::istream_iterator<i32>{});
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3});
    }
}

// ===========================================================================
// ranges 接口
// ===========================================================================
TEST_CASE("inlined_array: ranges 接口", "[inlined_array][ranges]") {
    SECTION("insert(forward + sized)") {
        inlined_array<i32, 8> A{1, 4};
        std::vector<i32> V{2, 3};
        A.insert(A.begin() + 1, V);
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3, 4});
    }

    SECTION("insert(input range)") {
        inlined_array<i32, 8> A{1, 4};
        std::istringstream Stream("2 3");
        A.insert(A.begin() + 1, std::ranges::istream_view<i32>(Stream));
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3, 4});
    }

    SECTION("append(sized / 非 sized)") {
        inlined_array<i32, 8> A{1};
        std::vector<i32> V{2, 3, 4, 5};
        A.append(V);
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3, 4, 5});
        A.append(V | std::views::filter([](i32 X) { return X % 2 == 0; }));
        REQUIRE(A == inlined_array<i32, 8>{1, 2, 3, 4, 5, 2, 4});
    }

    SECTION("prepend / assign") {
        inlined_array<i32, 8> A{2, 3};
        A.prepend(std::vector<i32>{0, 1});
        REQUIRE(A == inlined_array<i32, 8>{0, 1, 2, 3});
        A.assign(std::vector<i32>{9, 8});
        REQUIRE(A == inlined_array<i32, 8>{9, 8});
    }
}

// ===========================================================================
// 拷贝 / 移动 / swap
// ===========================================================================
TEST_CASE("inlined_array: 拷贝移动与swap", "[inlined_array][copy_move]") {
    SECTION("拷贝赋值(内联→堆→内联)") {
        inlined_array<i32, 4> A{1, 2, 3};
        inlined_array<i32, 4> B{9, 9, 9, 9, 9};
        REQUIRE_FALSE(B.isInlined());
        B = A;
        REQUIRE(B.size() == 3);
        REQUIRE(B[2] == 3);
        B[0] = 99;
        REQUIRE(A[0] == 1);
    }

    SECTION("自赋值") {
        inlined_array<i32, 4> A{1, 2, 3};
        A = A;
        REQUIRE(A.size() == 3);
        A = std::move(A);
        REQUIRE(A.size() == 3);
    }

    SECTION("移动赋值(堆→堆偷取 / 内联→堆)") {
        inlined_array<i32, 4> A{1, 2, 3, 4, 5};
        inlined_array<i32, 4> B;
        B = std::move(A);
        REQUIRE(B.size() == 5);
        REQUIRE_FALSE(B.isInlined());
        REQUIRE(A.empty());

        inlined_array<i32, 4> C{7, 8};
        B = std::move(C); // 内联源 → 逐个移动
        REQUIRE(B.size() == 2);
        REQUIRE(B[1] == 8);
        REQUIRE(C.empty());
    }

    SECTION("swap: 内联↔内联 / 堆↔堆 / 堆↔内联") {
        inlined_array<i32, 4> A{1, 2};
        inlined_array<i32, 4> B{9};
        A.swap(B);
        REQUIRE(A == inlined_array<i32, 4>{9});
        REQUIRE(B == inlined_array<i32, 4>{1, 2});

        inlined_array<i32, 4> C{1, 2, 3, 4, 5};
        inlined_array<i32, 4> D{6, 7, 8, 9, 0};
        C.swap(D); // 堆↔堆
        REQUIRE(C == inlined_array<i32, 4>{6, 7, 8, 9, 0});
        REQUIRE(D == inlined_array<i32, 4>{1, 2, 3, 4, 5});

        C.swap(B); // 堆↔内联
        REQUIRE(C == inlined_array<i32, 4>{1, 2});
        REQUIRE(B == inlined_array<i32, 4>{6, 7, 8, 9, 0});

        using std::swap;
        swap(A, C); // ADL
        REQUIRE(A == inlined_array<i32, 4>{1, 2});
        REQUIRE(C == inlined_array<i32, 4>{9});
    }

    SECTION("initializer_list 赋值") {
        inlined_array<i32, 4> A{1, 2, 3};
        A = {7, 8};
        REQUIRE(A == inlined_array<i32, 4>{7, 8});
    }
}

// ===========================================================================
// 比较
// ===========================================================================
TEST_CASE("inlined_array: 比较", "[inlined_array][compare]") {
    inlined_array<i32, 4> A{1, 2, 3};
    inlined_array<i32, 4> B{1, 2, 3};
    inlined_array<i32, 4> C{1, 2, 4};
    REQUIRE(A == B);
    REQUIRE(A != C);
    REQUIRE(A < C);
    REQUIRE(A > inlined_array<i32, 4>{1, 2});
    REQUIRE((A <=> C) < 0);
    REQUIRE((A <=> A) == 0);
}

// ===========================================================================
// 生命周期: 构造/析构配对
// ===========================================================================
TEST_CASE("inlined_array: 构造析构配对(无泄漏/无双重析构)", "[inlined_array][lifetime]") {
    Tracker::GConstructed = 0;
    Tracker::GDestroyed   = 0;
    {
        inlined_array<Tracker, 4> A;
        for (i32 I = 0; I < 10; ++I) {
            A.emplace(I);
        }
        REQUIRE_FALSE(A.isInlined());
        A.insert(A.begin() + 5, 3, Tracker{-1});
        A.insert(A.begin(), Tracker{42});
        A.erase(A.begin(), A.begin() + 4);
        A.resize(12, Tracker{7});
        A.resize(6);
        A.shrink();
        REQUIRE_FALSE(A.isInlined()); // size 6 > 4 → 堆收缩到 6
        REQUIRE(A.capacity() == 6);
        A.append(Tracker{99});
        A.emplace(100);
        A.pop();
        inlined_array<Tracker, 4> B(A);
        inlined_array<Tracker, 4> C(std::move(B));
        C.clear();
    }
    REQUIRE(Tracker::GConstructed == Tracker::GDestroyed);
}

// ===========================================================================
// 异常安全: 失败回滚
// ===========================================================================
TEST_CASE("inlined_array: 异常安全回滚", "[inlined_array][exception]") {
    REQUIRE(ThrowingCopy::GAlive == 0);
    ThrowingCopy::GCopyBudget = 1000;

    SECTION("append 触发切堆失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 4> A;
        for (i32 I = 0; I < 4; ++I) {
            ThrowingCopy::GCopyBudget = 100;
            A.append(ThrowingCopy{I});
        }
        REQUIRE(A.isInlined());
        ThrowingCopy::GCopyBudget = 2; // 搬迁中途耗尽
        REQUIRE_THROWS_AS(A.append(ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 4);
        REQUIRE(A.isInlined());
        for (usize I = 0; I < 4; ++I) {
            REQUIRE(A[I].Value == static_cast<i32>(I));
        }
        ThrowingCopy::GCopyBudget = 100;
        A.append(ThrowingCopy{9}); // 失败后仍可用
        REQUIRE(A.size() == 5);
    }

    SECTION("insert 填充失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 4> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 2; // staging 第 3 个副本失败(grow 已先行成功)
        REQUIRE_THROWS_AS(A.insert(A.begin() + 1, 4, ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 2); // 基本保证: 内容不变, 但可能已切到堆
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
        ThrowingCopy::GCopyBudget = 100;
        A.append(ThrowingCopy{3}); // 失败后仍可用
        REQUIRE(A.size() == 3);
    }

    SECTION("insert 单元素(右移路径)失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 8> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 0;
        REQUIRE_THROWS_AS(A.insert(A.begin() + 1, ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("resize 扩大失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 4> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 1; // 第 2 个值构造失败
        REQUIRE_THROWS_AS(A.resize(6, ThrowingCopy{7}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("assign 失败: 数组为空但有效") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 4> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 1;
        REQUIRE_THROWS_AS(A.assign(5, ThrowingCopy{7}), std::runtime_error);
        REQUIRE(A.size() == 0); // 回滚后为空(clear 已执行)
        ThrowingCopy::GCopyBudget = 100;
        A.append(ThrowingCopy{9});
        REQUIRE(A.size() == 1);
    }

    SECTION("shrink 迁回失败: 堆状态不变") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 4> A;
        for (i32 I = 0; I < 6; ++I) {
            ThrowingCopy::GCopyBudget = 100;
            A.append(ThrowingCopy{I});
        }
        REQUIRE_FALSE(A.isInlined());
        A.pop();
        A.pop(); // size 4 → 可迁回内联
        ThrowingCopy::GCopyBudget = 2; // 迁回第 3 个元素失败
        REQUIRE_THROWS_AS(A.shrink(), std::runtime_error);
        REQUIRE_FALSE(A.isInlined()); // 堆存储保留
        REQUIRE(A.size() == 4);
    }

    SECTION("拷贝构造失败: 无泄漏") {
        ThrowingCopy::GCopyBudget = 100;
        inlined_array<ThrowingCopy, 4> A;
        A.append(ThrowingCopy{1});
        A.append(ThrowingCopy{2});
        A.append(ThrowingCopy{3});
        ThrowingCopy::GCopyBudget = 1;
        bool Threw = false;
        try {
            inlined_array<ThrowingCopy, 4> B(A);
        } catch (const std::runtime_error&) {
            Threw = true;
        }
        REQUIRE(Threw);
    }
}

// ===========================================================================
// 有状态分配器
// ===========================================================================
TEST_CASE("inlined_array: 有状态分配器", "[inlined_array][allocator]") {
    using AllocType = TestAlloc<i32>;
    using ArrayType = inlined_array<i32, 4, AllocType>;

    SECTION("分配/释放配对(内联与堆混用)") {
        usize AllocCount   = 0;
        usize DeallocCount = 0;
        {
            ArrayType A(AllocType{1, &AllocCount, &DeallocCount});
            for (i32 I = 0; I < 100; ++I) {
                A.append(I);
            }
            A.reserve(200);
            A.insert(A.begin() + 50, 10, -1);
            A.erase(A.begin(), A.begin() + 20);
            A.shrink();
            REQUIRE_FALSE(A.isInlined()); // size 90 > 内联容量 4 → 堆收缩到 90
            REQUIRE(A.capacity() == 90);
            ArrayType B(std::move(A));
        }
        REQUIRE(AllocCount > 0);
        REQUIRE(AllocCount == DeallocCount);
    }

    SECTION("移动赋值 + 不相等分配器: 逐个移动") {
        usize AllocCount   = 0;
        usize DeallocCount = 0;
        {
            ArrayType A(AllocType{1, &AllocCount, &DeallocCount});
            for (i32 I = 0; I < 10; ++I) {
                A.append(I);
            }
            ArrayType B(AllocType{2, &AllocCount, &DeallocCount});
            B.append(99);
            B = std::move(A);
            REQUIRE(B.size() == 10);
            REQUIRE(B[9] == 9);
            REQUIRE(A.empty());
        }
        REQUIRE(AllocCount == DeallocCount);
    }

    SECTION("getAllocator") {
        usize AllocCount   = 0;
        usize DeallocCount = 0;
        ArrayType A(AllocType{7, &AllocCount, &DeallocCount});
        REQUIRE(A.getAllocator().Id == 7);
    }
}

// ===========================================================================
// 仅移动类型
// ===========================================================================
TEST_CASE("inlined_array: 仅移动类型", "[inlined_array][move_only]") {
    inlined_array<std::unique_ptr<i32>, 4> A;
    A.emplace(std::make_unique<i32>(1));
    A.append(std::make_unique<i32>(2));
    REQUIRE(A.size() == 2);
    REQUIRE(*A[0] == 1);
    A.append(std::make_unique<i32>(3));
    A.append(std::make_unique<i32>(4));
    A.append(std::make_unique<i32>(5)); // 切堆
    REQUIRE_FALSE(A.isInlined());
    REQUIRE(*A[4] == 5);
    A.erase(A.begin());
    REQUIRE(A.size() == 4);
    REQUIRE(*A[0] == 2);
    inlined_array<std::unique_ptr<i32>, 4> B(std::move(A));
    REQUIRE(B.size() == 4);
    REQUIRE(A.empty());
    B.pop();
    REQUIRE(B.size() == 3);
}

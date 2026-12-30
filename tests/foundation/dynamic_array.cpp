//
// Created by Lzorn on 2026/12/30.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/containers/dynamic_array.hpp>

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

using pebble::foundation::dynamic_array;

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

// 拷贝/移动受预算限制的类型: 预算耗尽即抛, 用于异常安全回滚验证.
// 移动构造特意不标 noexcept → move_if_noexcept 回退到拷贝路径.
struct ThrowingCopy {
    inline static usize GCopyBudget = 0;   // 剩余可执行的成功拷贝/移动次数
    inline static i32   GAlive      = 0;   // 存活对象数(泄漏检测)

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

// 有状态分配器: 共享分配/释放计数, 用 Id 区分实例(不等性)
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
TEST_CASE("dynamic_array: 各种构造", "[dynamic_array][ctor]") {
    SECTION("默认构造") {
        dynamic_array<i32> A;
        REQUIRE(A.empty());
        REQUIRE(A.size() == 0);
        REQUIRE(A.capacity() == 0);
    }

    SECTION("指定大小(默认插入)") {
        dynamic_array<i32> A(5);
        REQUIRE(A.size() == 5);
        REQUIRE(A.capacity() == 5);
        for (i32 I = 0; I < 5; ++I) {
            REQUIRE(A[static_cast<usize>(I)] == 0);
        }
    }

    SECTION("指定大小(填充值)") {
        dynamic_array<std::string> A(3, "abc");
        REQUIRE(A.size() == 3);
        REQUIRE(A[0] == "abc");
        REQUIRE(A[2] == "abc");
    }

    SECTION("迭代器范围") {
        std::vector<i32> V{1, 2, 3, 4};
        dynamic_array<i32> A(V.begin(), V.end());
        REQUIRE(A.size() == 4);
        REQUIRE(A[3] == 4);
    }

    SECTION("initializer_list") {
        dynamic_array<i32> A{7, 8, 9};
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == 9);
    }

    SECTION("from_range(forward + sized)") {
        std::vector<i32> V{1, 2, 3, 4};
        dynamic_array<i32> A(std::from_range, V);
        REQUIRE(A.size() == 4);
        REQUIRE(A[3] == 4);
    }

    SECTION("from_range(input range)") {
        std::istringstream Stream("5 6 7");
        dynamic_array<i32> A(std::from_range, std::ranges::istream_view<i32>(Stream));
        REQUIRE(A.size() == 3);
        REQUIRE(A[0] == 5);
        REQUIRE(A[2] == 7);
    }

    SECTION("拷贝构造(深拷贝)") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B(A);
        REQUIRE(B.size() == 3);
        B[0] = 99;
        REQUIRE(A[0] == 1);
        REQUIRE(B[0] == 99);
    }

    SECTION("拷贝构造 + 分配器") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B(A, std::allocator<i32>{});
        REQUIRE(B.size() == 3);
        REQUIRE(B[2] == 3);
    }

    SECTION("移动构造") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B(std::move(A));
        REQUIRE(B.size() == 3);
        REQUIRE(B[2] == 3);
        REQUIRE(A.empty());
        REQUIRE(A.capacity() == 0);
    }

    SECTION("移动构造 + 相等分配器(偷取)") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B(std::move(A), std::allocator<i32>{});
        REQUIRE(B.size() == 3);
        REQUIRE(A.empty());
    }
}

// ===========================================================================
// 容量
// ===========================================================================
TEST_CASE("dynamic_array: 容量与增长策略", "[dynamic_array][capacity]") {
    SECTION("append 触发几何增长") {
        dynamic_array<i32> A;
        for (i32 I = 0; I < 100; ++I) {
            A.append(I);
        }
        REQUIRE(A.size() == 100);
        REQUIRE(A.capacity() == 128); // 1,2,4,8,...,128
        for (i32 I = 0; I < 100; ++I) {
            REQUIRE(A[static_cast<usize>(I)] == I);
        }
    }

    SECTION("reserve") {
        dynamic_array<i32> A{1, 2, 3};
        A.reserve(100);
        REQUIRE(A.capacity() == 100);
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == 3);
        A.reserve(50); // 小于当前容量: 无操作
        REQUIRE(A.capacity() == 100);
    }

    SECTION("shrink") {
        dynamic_array<i32> A{1, 2, 3};
        A.reserve(100);
        A.shrink();
        REQUIRE(A.capacity() == 3);
        REQUIRE(A.size() == 3);
        REQUIRE(A[2] == 3);

        A.clear();
        A.shrink();
        REQUIRE(A.capacity() == 0);
        REQUIRE(A.empty());
    }

    SECTION("max_size") {
        dynamic_array<i32> A;
        REQUIRE(A.max_size() > 0);
        REQUIRE(A.max_size() >= A.size());
    }

    SECTION("移动后空表可继续使用") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B(std::move(A));
        A.append(42);
        REQUIRE(A.size() == 1);
        REQUIRE(A[0] == 42);
        A.reserve(10);
        A.shrink();
        REQUIRE(A.size() == 1);
    }
}

// ===========================================================================
// 元素访问
// ===========================================================================
TEST_CASE("dynamic_array: 元素访问", "[dynamic_array][access]") {
    dynamic_array<i32> A{10, 20, 30};

    SECTION("operator[]") {
        REQUIRE(A[0] == 10);
        REQUIRE(A[2] == 30);
        A[1] = 99;
        REQUIRE(A[1] == 99);
    }

    SECTION("at") {
        REQUIRE(A.at(0) == 10);
        REQUIRE(A.at(2) == 30);
        REQUIRE_THROWS_AS(A.at(3), std::out_of_range);
    }

    SECTION("at 异常消息包含位置信息") {
        bool Threw = false;
        try {
            (void)A.at(5);
        } catch (const std::out_of_range& E) {
            Threw = true;
            CHECK(std::string_view(E.what()).find("dynamic_array::at") != std::string_view::npos);
        }
        REQUIRE(Threw);
    }

    SECTION("front/back") {
        REQUIRE(A.front() == 10);
        REQUIRE(A.back() == 30);
        A.front() = 1;
        A.back()  = 3;
        REQUIRE(A[0] == 1);
        REQUIRE(A[2] == 3);
    }

    SECTION("data") {
        REQUIRE(A.data() != nullptr);
        REQUIRE(*A.data() == 10);
        A.data()[1] = 42;
        REQUIRE(A[1] == 42);
    }

    SECTION("const 版本") {
        const dynamic_array<i32>& ConstRef = A;
        REQUIRE(ConstRef.at(1) == 20);
        REQUIRE(ConstRef.front() == 10);
        REQUIRE(ConstRef.data() != nullptr);
        REQUIRE(*ConstRef.cbegin() == 10);
        static_assert(std::is_same_v<decltype(ConstRef.data()), const i32*>);
        static_assert(std::is_same_v<decltype(ConstRef.begin()), dynamic_array<i32>::const_iterator>);
    }
}

// ===========================================================================
// append / pop / emplace / clear
// ===========================================================================
TEST_CASE("dynamic_array: append/pop/emplace/clear", "[dynamic_array][modify]") {
    SECTION("append 拷贝/移动") {
        dynamic_array<std::string> A;
        std::string S = "hello";
        A.append(S);
        A.append(std::string("world"));
        REQUIRE(A.size() == 2);
        REQUIRE(A[0] == "hello");
        REQUIRE(A[1] == "world");
        REQUIRE(S == "hello"); // 拷贝 append 不搬走源
    }

    SECTION("emplace 原地构造") {
        dynamic_array<std::string> A;
        A.emplace(3, 'a');
        A.emplace("bb");
        REQUIRE(A.size() == 2);
        REQUIRE(A[0] == "aaa");
        REQUIRE(A[1] == "bb");
    }

    SECTION("pop") {
        dynamic_array<i32> A{1, 2, 3};
        A.pop();
        REQUIRE(A.size() == 2);
        REQUIRE(A.back() == 2);
    }

    SECTION("clear") {
        dynamic_array<i32> A{1, 2, 3};
        A.clear();
        REQUIRE(A.empty());
        REQUIRE(A.size() == 0);
        REQUIRE(A.capacity() == 3); // clear 不释放容量
    }

    SECTION("append 填充/迭代器/范围") {
        dynamic_array<i32> A{1};
        A.append(2, 7);
        REQUIRE(A == dynamic_array<i32>{1, 7, 7});
        std::vector<i32> V{8, 9};
        A.append(V.begin(), V.end());
        REQUIRE(A == dynamic_array<i32>{1, 7, 7, 8, 9});
        A.append({10});
        REQUIRE(A.size() == 6);
        REQUIRE(A[5] == 10);
        A.append(V);
        REQUIRE(A.size() == 8);
        REQUIRE(A[7] == 9);
    }

    SECTION("prepend 系列") {
        dynamic_array<i32> A{3, 4};
        A.prepend(2);
        REQUIRE(A == dynamic_array<i32>{2, 3, 4});
        A.prepend(std::vector<i32>{0, 1});
        REQUIRE(A == dynamic_array<i32>{0, 1, 2, 3, 4});
        A.prepend({-1});
        REQUIRE(A.front() == -1);
    }

    SECTION("assign 范围") {
        dynamic_array<i32> A{9, 9, 9};
        A.assign(std::vector<i32>{1, 2, 3});
        REQUIRE(A == dynamic_array<i32>{1, 2, 3});
    }
}

// ===========================================================================
// insert: 单元素
// ===========================================================================
TEST_CASE("dynamic_array: insert 单元素", "[dynamic_array][insert]") {
    SECTION("原地: 头部/中部/尾部") {
        dynamic_array<i32> A{1, 2, 3, 4, 5};
        A.reserve(10); // 确保走原地路径
        A.insert(A.begin(), 0);
        REQUIRE(A.size() == 6);
        REQUIRE(A[0] == 0);
        A.insert(A.begin() + 3, 99);
        REQUIRE(A.size() == 7);
        REQUIRE(A[3] == 99);
        A.insert(A.end(), 6);
        REQUIRE(A.size() == 8);
        REQUIRE(A[7] == 6);
        REQUIRE(A == dynamic_array<i32>{0, 1, 2, 99, 3, 4, 5, 6});
    }

    SECTION("重分配: 头部/中部/尾部") {
        dynamic_array<i32> A{1, 2, 3};
        A.insert(A.begin(), 0);          // 容量耗尽 → 重分配
        REQUIRE(A.size() == 4);
        REQUIRE(A[0] == 0);
        REQUIRE(A.capacity() > 4);
        A.insert(A.begin() + 2, 99);     // 仍有空间 → 原地
        REQUIRE(A[2] == 99);
        A.insert(A.end(), 4);            // 原地尾部
        REQUIRE(A.size() == 6);
        REQUIRE(A[5] == 4);
        REQUIRE(A == dynamic_array<i32>{0, 1, 99, 2, 3, 4});
    }

    SECTION("移动语义插入") {
        dynamic_array<std::string> A{"a", "c"};
        std::string S = "b";
        A.insert(A.begin() + 1, std::move(S));
        REQUIRE(A.size() == 3);
        REQUIRE(A[1] == "b");
    }

    SECTION("返回迭代器指向新元素") {
        dynamic_array<i32> A{1, 3};
        auto It = A.insert(A.begin() + 1, 2);
        REQUIRE(*It == 2);
        REQUIRE(It - A.begin() == 1);
    }
}

// ===========================================================================
// insert: 填充
// ===========================================================================
TEST_CASE("dynamic_array: insert 填充", "[dynamic_array][insert]") {
    SECTION("原地路径") {
        dynamic_array<i32> A{1, 2, 5, 6};
        A.reserve(10);
        A.insert(A.begin() + 2, 2, 9);
        REQUIRE(A == dynamic_array<i32>{1, 2, 9, 9, 5, 6});
    }

    SECTION("重分配路径") {
        dynamic_array<i32> A{1, 4};
        A.insert(A.begin() + 1, 3, 7);
        REQUIRE(A == dynamic_array<i32>{1, 7, 7, 7, 4});
    }

    SECTION("插入 0 个") {
        dynamic_array<i32> A{1, 2};
        auto It = A.insert(A.begin() + 1, 0, 5);
        REQUIRE(A.size() == 2);
        REQUIRE(It - A.begin() == 1);
    }

    SECTION("尾部插入填充") {
        dynamic_array<i32> A{1, 2};
        A.insert(A.end(), 2, 3);
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 3});
    }
}

// ===========================================================================
// insert: 迭代器范围
// ===========================================================================
TEST_CASE("dynamic_array: insert 迭代器范围", "[dynamic_array][insert]") {
    SECTION("原地路径") {
        dynamic_array<i32> A{1, 2, 7, 8};
        std::vector<i32> V{3, 4};
        A.reserve(10);
        A.insert(A.begin() + 2, V.begin(), V.end());
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4, 7, 8});
    }

    SECTION("重分配路径") {
        dynamic_array<i32> A{1, 4};
        std::vector<i32> V{2, 3};
        A.insert(A.begin() + 1, V.begin(), V.end());
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4});
    }

    SECTION("input iterator") {
        dynamic_array<i32> A{1, 4};
        std::istringstream Stream("2 3");
        A.insert(A.begin() + 1, std::istream_iterator<i32>(Stream), std::istream_iterator<i32>{});
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4});
    }

    SECTION("initializer_list") {
        dynamic_array<i32> A{1, 4};
        A.insert(A.begin() + 1, {2, 3});
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4});
    }
}

// ===========================================================================
// erase
// ===========================================================================
TEST_CASE("dynamic_array: erase", "[dynamic_array][erase]") {
    SECTION("单元素") {
        dynamic_array<i32> A{1, 2, 3, 4, 5};
        auto It = A.erase(A.begin() + 2);
        REQUIRE(A == dynamic_array<i32>{1, 2, 4, 5});
        REQUIRE(*It == 4); // 返回被删元素的下一个
    }

    SECTION("范围") {
        dynamic_array<i32> A{1, 2, 3, 4, 5};
        auto It = A.erase(A.begin() + 1, A.begin() + 3);
        REQUIRE(A == dynamic_array<i32>{1, 4, 5});
        REQUIRE(*It == 4);
    }

    SECTION("空范围") {
        dynamic_array<i32> A{1, 2, 3};
        auto It = A.erase(A.begin() + 1, A.begin() + 1);
        REQUIRE(A.size() == 3);
        REQUIRE(It - A.begin() == 1);
    }

    SECTION("删除全部") {
        dynamic_array<i32> A{1, 2, 3};
        A.erase(A.begin(), A.end());
        REQUIRE(A.empty());
    }
}

// ===========================================================================
// resize
// ===========================================================================
TEST_CASE("dynamic_array: resize", "[dynamic_array][resize]") {
    SECTION("扩大(默认值, 原地)") {
        dynamic_array<std::string> A{"a", "b"};
        A.reserve(8);
        A.resize(5);
        REQUIRE(A.size() == 5);
        REQUIRE(A[0] == "a");
        REQUIRE(A[1] == "b");
        REQUIRE(A[4].empty());
    }

    SECTION("扩大(默认值, 重分配)") {
        dynamic_array<std::string> A{"a", "b"};
        A.resize(5);
        REQUIRE(A.size() == 5);
        REQUIRE(A[4].empty());
    }

    SECTION("扩大(填充值, 原地)") {
        dynamic_array<i32> A{1, 2};
        A.reserve(8);
        A.resize(5, 7);
        REQUIRE(A == dynamic_array<i32>{1, 2, 7, 7, 7});
    }

    SECTION("扩大(填充值, 重分配)") {
        dynamic_array<i32> A{1, 2};
        A.resize(5, 7);
        REQUIRE(A == dynamic_array<i32>{1, 2, 7, 7, 7});
    }

    SECTION("缩小") {
        dynamic_array<i32> A{1, 2, 3, 4, 5};
        A.resize(2);
        REQUIRE(A.size() == 2);
        REQUIRE(A[1] == 2);
    }

    SECTION("resize(0)") {
        dynamic_array<i32> A{1, 2, 3};
        A.resize(0);
        REQUIRE(A.empty());
    }
}

// ===========================================================================
// assign
// ===========================================================================
TEST_CASE("dynamic_array: assign", "[dynamic_array][assign]") {
    SECTION("填充") {
        dynamic_array<std::string> A;
        A.assign(3, "x");
        REQUIRE(A == dynamic_array<std::string>{"x", "x", "x"});
        A.assign(1, "y"); // 复用现有容量
        REQUIRE(A == dynamic_array<std::string>{"y"});
        A.assign(5, "z"); // 触发重分配
        REQUIRE(A.size() == 5);
        REQUIRE(A[4] == "z");
    }

    SECTION("迭代器范围") {
        dynamic_array<i32> A{9, 9, 9};
        std::vector<i32> V{1, 2};
        A.assign(V.begin(), V.end());
        REQUIRE(A == dynamic_array<i32>{1, 2});
    }

    SECTION("initializer_list") {
        dynamic_array<i32> A{9, 9, 9};
        A.assign({1, 2, 3});
        REQUIRE(A == dynamic_array<i32>{1, 2, 3});
    }
}

// ===========================================================================
// 迭代器
// ===========================================================================
TEST_CASE("dynamic_array: 迭代器", "[dynamic_array][iterator]") {
    dynamic_array<i32> A{10, 20, 30, 40};

    SECTION("前向/后向遍历") {
        i32 Sum = 0;
        for (auto V : A) { Sum += V; }
        REQUIRE(Sum == 100);
        for (auto It = A.rbegin(); It != A.rend(); ++It) { Sum -= *It; }
        REQUIRE(Sum == 0);
    }

    SECTION("随机访问运算") {
        auto It = A.begin();
        It += 2;
        REQUIRE(*It == 30);
        REQUIRE(It[1] == 40);
        REQUIRE(*(It - 1) == 20);
        REQUIRE(It - A.begin() == 2);
        REQUIRE(A.end() - A.begin() == 4);
        --It;
        REQUIRE(*It == 20);
        ++It;
        REQUIRE(*It == 30);
        auto It2 = A.begin() + 3;
        REQUIRE(It2 > It);
        REQUIRE(It2 - It == 1);
    }

    SECTION("const 迭代器转换") {
        auto It = A.begin();
        dynamic_array<i32>::const_iterator CIt = It; // 非 const → const 转换
        REQUIRE(*CIt == 10);
        REQUIRE(A.begin() == A.cbegin());
    }

    SECTION("operator->") {
        dynamic_array<std::string> S{"hello"};
        REQUIRE(S.begin()->size() == 5);
    }

    SECTION("标准算法兼容") {
        dynamic_array<i32> B{4, 1, 3, 2};
        std::sort(B.begin(), B.end());
        REQUIRE(B == dynamic_array<i32>{1, 2, 3, 4});
        REQUIRE(std::accumulate(B.begin(), B.end(), 0) == 10);
        std::reverse(B.begin(), B.end());
        REQUIRE(B == dynamic_array<i32>{4, 3, 2, 1});
        REQUIRE(static_cast<usize>(std::distance(B.begin(), B.end())) == B.size());
    }
}

// ===========================================================================
// ranges API
// ===========================================================================
TEST_CASE("dynamic_array: ranges API", "[dynamic_array][ranges]") {
    SECTION("insert(forward + sized)") {
        std::vector<i32> V{5, 6, 7};
        dynamic_array<i32> A{1, 4};
        A.insert(A.begin() + 1, V);
        REQUIRE(A == dynamic_array<i32>{1, 5, 6, 7, 4});
    }

    SECTION("insert(input range)") {
        dynamic_array<i32> A{1, 4};
        std::istringstream Stream("2 3");
        A.insert(A.begin() + 1, std::ranges::istream_view<i32>(Stream));
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4});
    }

    SECTION("append(sized / 非 sized)") {
        dynamic_array<i32> A{1};
        std::vector<i32> V{2, 3, 4, 5};
        A.append(V);
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4, 5});
        A.append(V | std::views::filter([](i32 X) { return X % 2 == 0; }));
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4, 5, 2, 4});
    }

    SECTION("prepend") {
        dynamic_array<i32> A{2, 3};
        std::vector<i32> V{0, 1};
        A.prepend(V);
        REQUIRE(A == dynamic_array<i32>{0, 1, 2, 3});
    }

    SECTION("assign(sized / 非 sized)") {
        dynamic_array<i32> A{9, 9, 9};
        std::vector<i32> V{1, 2, 3, 4};
        A.assign(V);
        REQUIRE(A == dynamic_array<i32>{1, 2, 3, 4});
        A.assign(V | std::views::filter([](i32 X) { return X > 2; }));
        REQUIRE(A == dynamic_array<i32>{3, 4});
    }
}

// ===========================================================================
// 拷贝 / 移动 / swap
// ===========================================================================
TEST_CASE("dynamic_array: 拷贝移动与swap", "[dynamic_array][copy_move]") {
    SECTION("拷贝赋值") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B{9, 9, 9, 9, 9};
        B = A;
        REQUIRE(B == A);
        B[0] = 99;
        REQUIRE(A[0] == 1); // 深拷贝
    }

    SECTION("拷贝自赋值") {
        dynamic_array<i32> A{1, 2, 3};
        A = A;
        REQUIRE(A.size() == 3);
    }

    SECTION("移动赋值") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B;
        B = std::move(A);
        REQUIRE(B == dynamic_array<i32>{1, 2, 3});
        REQUIRE(A.empty());
    }

    SECTION("移动自赋值") {
        dynamic_array<i32> A{1, 2, 3};
        A = std::move(A);
        REQUIRE(A.size() == 3);
    }

    SECTION("initializer_list 赋值") {
        dynamic_array<i32> A{1, 2, 3, 4, 5};
        A = {7, 8};
        REQUIRE(A == dynamic_array<i32>{7, 8});
    }

    SECTION("成员 swap / ADL swap") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B{9};
        A.swap(B);
        REQUIRE(A == dynamic_array<i32>{9});
        REQUIRE(B == dynamic_array<i32>{1, 2, 3});
        using std::swap;
        swap(A, B);
        REQUIRE(A == dynamic_array<i32>{1, 2, 3});
        REQUIRE(B == dynamic_array<i32>{9});
    }
}

// ===========================================================================
// 比较
// ===========================================================================
TEST_CASE("dynamic_array: 比较", "[dynamic_array][compare]") {
    SECTION("相等/不等") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B{1, 2, 3};
        dynamic_array<i32> C{1, 2, 4};
        REQUIRE(A == B);
        REQUIRE(A != C);
        REQUIRE(dynamic_array<i32>{} == dynamic_array<i32>{});
    }

    SECTION("字典序") {
        dynamic_array<i32> A{1, 2, 3};
        dynamic_array<i32> B{1, 2, 4};
        dynamic_array<i32> C{1, 2};
        REQUIRE(A < B);
        REQUIRE(A > C);        // 公共前缀相等时长的更大
        REQUIRE((A <=> B) < 0);
        REQUIRE((A <=> C) > 0);
        REQUIRE((A <=> A) == 0);
    }
}

// ===========================================================================
// 生命周期: 构造/析构配对
// ===========================================================================
TEST_CASE("dynamic_array: 构造析构配对(无泄漏/无双重析构)", "[dynamic_array][lifetime]") {
    Tracker::GConstructed = 0;
    Tracker::GDestroyed   = 0;
    {
        dynamic_array<Tracker> A;
        A.reserve(64);
        for (i32 I = 0; I < 50; ++I) {
            A.emplace(I);
        }
        A.insert(A.begin() + 25, 10, Tracker{-1});   // 原地填充插入
        A.insert(A.begin(), Tracker{42});            // 原地单元素
        A.erase(A.begin(), A.begin() + 5);
        A.resize(60, Tracker{7});                    // 原地扩大
        A.resize(30);
        A.shrink();
        A.append(Tracker{99});
        A.emplace(100);
        A.pop();
        dynamic_array<Tracker> B(A);                 // 拷贝
        dynamic_array<Tracker> C(std::move(B));      // 移动
        C.clear();
    }
    REQUIRE(Tracker::GConstructed == Tracker::GDestroyed);
}

// ===========================================================================
// 异常安全: 失败回滚
// ===========================================================================
TEST_CASE("dynamic_array: 异常安全回滚", "[dynamic_array][exception]") {
    // 每个 SECTION 独立设置预算: 构造阶段预算充足, 触发操作前才收紧.
    // 前置 REQUIRE 在每个 SECTION 重跑本函数体时执行, 恰好验证上一个 SECTION 无泄漏.
    REQUIRE(ThrowingCopy::GAlive == 0);
    ThrowingCopy::GCopyBudget = 1000;

    SECTION("emplace 触发扩容失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A;
        A.reserve(4);
        for (i32 I = 0; I < 4; ++I) {
            ThrowingCopy::GCopyBudget = 100;
            A.append(ThrowingCopy{I});
        }
        const usize OldCapacity = A.capacity();
        const usize OldSize     = A.size();
        ThrowingCopy::GCopyBudget = 2; // 扩容复制中途耗尽
        REQUIRE_THROWS_AS(A.emplace(9), std::runtime_error);
        REQUIRE(A.size() == OldSize);
        REQUIRE(A.capacity() == OldCapacity);
        for (usize I = 0; I < OldSize; ++I) {
            REQUIRE(A[I].Value == static_cast<i32>(I));
        }
        ThrowingCopy::GCopyBudget = 100;
        A.emplace(9); // 失败后仍可用
        REQUIRE(A.size() == OldSize + 1);
    }

    SECTION("insert 单元素(重分配)失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 1;
        REQUIRE_THROWS_AS(A.insert(A.begin() + 1, ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("insert 单元素(原地)失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A{ThrowingCopy{1}, ThrowingCopy{2}};
        A.reserve(8);
        ThrowingCopy::GCopyBudget = 0; // 第一个拷贝即失败, 且发生在任何修改之前
        REQUIRE_THROWS_AS(A.insert(A.begin() + 1, ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("insert 填充(原地)失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A{ThrowingCopy{1}, ThrowingCopy{2}};
        A.reserve(8);
        ThrowingCopy::GCopyBudget = 2; // staging 第 3 个副本失败
        REQUIRE_THROWS_AS(A.insert(A.begin() + 1, 4, ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("insert 填充(重分配)失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 2;
        REQUIRE_THROWS_AS(A.insert(A.begin() + 1, 4, ThrowingCopy{9}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("resize(填充, 重分配)失败: 数组不变") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A{ThrowingCopy{1}, ThrowingCopy{2}};
        ThrowingCopy::GCopyBudget = 1; // 第二个元素复制失败
        REQUIRE_THROWS_AS(A.resize(8, ThrowingCopy{7}), std::runtime_error);
        REQUIRE(A.size() == 2);
        REQUIRE(A[0].Value == 1);
        REQUIRE(A[1].Value == 2);
    }

    SECTION("拷贝构造失败: 无泄漏") {
        ThrowingCopy::GCopyBudget = 100;
        dynamic_array<ThrowingCopy> A;
        A.append(ThrowingCopy{1});
        A.append(ThrowingCopy{2});
        A.append(ThrowingCopy{3});
        ThrowingCopy::GCopyBudget = 1;
        bool Threw = false;
        try {
            dynamic_array<ThrowingCopy> B(A);
        } catch (const std::runtime_error&) {
            Threw = true;
        }
        REQUIRE(Threw);
    }
}

// ===========================================================================
// 有状态分配器
// ===========================================================================
TEST_CASE("dynamic_array: 有状态分配器", "[dynamic_array][allocator]") {
    using AllocType = TestAlloc<i32>;
    using ArrayType = dynamic_array<i32, AllocType>;

    SECTION("分配/释放配对") {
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
            ArrayType B(std::move(A));
        }
        REQUIRE(AllocCount > 0);
        REQUIRE(AllocCount == DeallocCount);
    }

    SECTION("移动构造 + 不相等分配器: 逐个移动") {
        usize AllocCount   = 0;
        usize DeallocCount = 0;
        {
            ArrayType A(AllocType{1, &AllocCount, &DeallocCount});
            for (i32 I = 0; I < 10; ++I) {
                A.append(I);
            }
            ArrayType B(std::move(A), AllocType{2, &AllocCount, &DeallocCount});
            REQUIRE(B.size() == 10);
            REQUIRE(B[9] == 9);
            REQUIRE(A.empty());
        } // 析构完成后才检查平衡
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
        } // 析构完成后才检查平衡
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
TEST_CASE("dynamic_array: 仅移动类型", "[dynamic_array][move_only]") {
    dynamic_array<std::unique_ptr<i32>> A;
    A.emplace(std::make_unique<i32>(1));
    A.append(std::make_unique<i32>(2));
    REQUIRE(A.size() == 2);
    REQUIRE(*A[0] == 1);
    REQUIRE(*A[1] == 2);

    A.insert(A.begin() + 1, std::make_unique<i32>(3));
    REQUIRE(A.size() == 3);
    REQUIRE(*A[1] == 3);

    A.erase(A.begin());
    REQUIRE(A.size() == 2);
    REQUIRE(*A[0] == 3);

    dynamic_array<std::unique_ptr<i32>> B(std::move(A));
    REQUIRE(B.size() == 2);
    REQUIRE(A.empty());

    B.pop();
    REQUIRE(B.size() == 1);
}

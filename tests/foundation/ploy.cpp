//
// Created by Lzorn on 2026/12/31.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/utilities/ploy.hpp>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <foundation/memory/facade/heap.hpp>

using pebble::foundation::PloySig;
using pebble::foundation::bad_ploy_access;
using pebble::foundation::bad_ploy_cast;
using pebble::foundation::ploy;
using pebble::foundation::ployCast;
using pebble::foundation::ployCastPtr;
using pebble::foundation::ployEmpty;
using pebble::foundation::ployType;
using pebble::foundation::ploy_extends;
using pebble::foundation::ploy_interface;
using pebble::foundation::ploy_members;
using pebble::foundation::ploy_self;

namespace {

// ───────────────────────── 基础接口: 形状 ─────────────────────────
struct i_shape {
    template <typename Base>
    struct Interface : Base {
        i32 area() const {
            return pebble::foundation::ployCall<0>(*this);
        }

        void scale(i32 Factor) {
            pebble::foundation::ployCall<1>(*this, Factor);
        }
    };

    template <typename Ty>
    using Members = ploy_members<&Ty::area, &Ty::scale>;
};

struct circle {
    i32 Radius = 10;

    i32 area() const { return 3 * Radius * Radius; }
    void scale(i32 Factor) { Radius *= Factor; }
};

struct square { // 4 字节, 原地存储
    i32 Side = 4;

    i32 area() const { return Side * Side; }
    void scale(i32 Factor) { Side *= Factor; }
};

struct big_shape { // > 16 字节, 堆存储
    std::array<char, 64> Padding{};
    i32 Value = 5;

    i32 area() const { return Value; }
    void scale(i32 Factor) { Value *= Factor; }
};

// ─────────── 类型性质（编译期约束） ───────────
static_assert(sizeof(ploy<i_shape>) == sizeof(void *) * 3);
static_assert(std::is_nothrow_move_constructible_v<ploy<i_shape>>);
static_assert(std::is_nothrow_move_assignable_v<ploy<i_shape>>);
static_assert(std::is_copy_constructible_v<ploy<i_shape>>);
static_assert(std::is_copy_assignable_v<ploy<i_shape>>);
static_assert(std::is_default_constructible_v<ploy<i_shape>>);
static_assert(ploy_interface<circle, i_shape>);
static_assert(ploy_interface<big_shape, i_shape>);
static_assert(!ploy_interface<i32, i_shape>);
static_assert(!std::is_constructible_v<ploy<i_shape>, i32>);

TEST_CASE("ploy: 构造与成员分发（原地存储）") {
    ploy<i_shape> Shape = circle{2};
    REQUIRE(Shape.area() == 12);
    Shape.scale(3);
    REQUIRE(Shape.area() == 108);

    // 非 const 成员 + const 成员都经 vtable 分发
    Shape = square{5};
    REQUIRE(Shape.area() == 25);
    Shape.scale(2);
    REQUIRE(Shape.area() == 100);
}

TEST_CASE("ploy: 构造与成员分发（引擎堆存储）") {
    ploy<i_shape> Shape = big_shape{};
    REQUIRE(Shape.area() == 5);
    Shape.scale(7);
    REQUIRE(Shape.area() == 35);

    // 验证存储归引擎堆所有（堆路径），而非 SBO 缓冲
    REQUIRE(pebble::foundation::memory::heap::instance().isOwnerOf(&ployCast<big_shape>(Shape)));

    ploy<i_shape> InSitu = circle{1};
    REQUIRE_FALSE(pebble::foundation::memory::heap::instance().isOwnerOf(&ployCast<circle>(InSitu)));
}

TEST_CASE("ploy: 拷贝语义（原地与堆路径各自独立）") {
    ploy<i_shape> SmallA = circle{3};
    ploy<i_shape> SmallB = SmallA;
    REQUIRE(SmallB.area() == 27);
    SmallA.scale(2);
    REQUIRE(SmallA.area() == 108);
    REQUIRE(SmallB.area() == 27); // 深拷贝, 互不影响

    ploy<i_shape> BigA = big_shape{};
    ploy<i_shape> BigB = BigA;
    REQUIRE(BigB.area() == 5);
    BigA.scale(9);
    REQUIRE(BigA.area() == 45);
    REQUIRE(BigB.area() == 5);
}

TEST_CASE("ploy: 移动语义") {
    ploy<i_shape> Source = circle{4};
    ploy<i_shape> Target = std::move(Source);
    REQUIRE(Target.area() == 48);
    REQUIRE(Source.isEmpty());
    REQUIRE(ployEmpty(Source));

    ploy<i_shape> Big = big_shape{};
    ploy<i_shape> BigTarget = std::move(Big);
    REQUIRE(BigTarget.area() == 5);
    REQUIRE(Big.isEmpty());
}

TEST_CASE("ploy: 赋值 / reset / swap / 空查询") {
    ploy<i_shape> Shape = circle{2};
    Shape = square{3}; // 从具体类型赋值（跨存储方式）
    REQUIRE(Shape.area() == 9);

    ploy<i_shape> Other = big_shape{};
    Shape = Other; // 拷贝赋值（堆 <- 堆）
    REQUIRE(Shape.area() == 5);
    Other.scale(2);
    REQUIRE(Shape.area() == 5);

    Shape.reset();
    REQUIRE(Shape.isEmpty());
    REQUIRE_FALSE(static_cast<bool>(Shape));
    REQUIRE(ployEmpty(Shape));

    Shape = circle{6};
    REQUIRE(static_cast<bool>(Shape));
    REQUIRE_FALSE(Shape.isEmpty());

    ploy<i_shape> Swapped = big_shape{};
    Shape.swap(Swapped); // 混合 swap: 原地 <-> 堆
    REQUIRE(ployCast<big_shape>(Shape).Value == 5);
    REQUIRE(ployCast<circle>(Swapped).Radius == 6);

    swap(Shape, Swapped); // 自由函数 swap（ADL）
    REQUIRE(ployCast<circle>(Shape).Radius == 6);
    REQUIRE(ployCast<big_shape>(Swapped).Value == 5);

    std::swap(Shape, Swapped); // 标准 swap（经移动）
    REQUIRE(ployCast<big_shape>(Shape).Value == 5);
    REQUIRE(ployCast<circle>(Swapped).Radius == 6);
}

TEST_CASE("ploy: ployCast / ployCastPtr / ployType") {
    ploy<i_shape> Shape = circle{1};
    REQUIRE(ployCast<circle>(Shape).Radius == 1);
    REQUIRE(ployCastPtr<circle>(Shape) != nullptr);
    REQUIRE(ployCastPtr<square>(Shape) == nullptr);
    REQUIRE(ployType(Shape) == typeid(circle));

    // const ploy -> const 引用
    ploy<i_shape> const& ConstShape = Shape;
    static_assert(std::same_as<decltype(ployCast<circle>(ConstShape)), circle const&>);
    REQUIRE(ployCast<circle>(ConstShape).Radius == 1);

    // 空 ploy 的 type 查询
    ploy<i_shape> Empty;
    REQUIRE(ployType(Empty) == typeid(void));
}

TEST_CASE("ploy: 经引擎异常系统抛错（GErrorObserver 可观测）") {
    // error_observer 是函数指针, 经全局变量间接记录观测消息
    static std::string GObserved;
    GObserved.clear();
    pebble::foundation::GErrorObserver = [](std::string_view Message, std::source_location) noexcept {
        GObserved = Message;
    };
    struct ObserverGuard {
        ~ObserverGuard() { pebble::foundation::GErrorObserver = nullptr; }
    } Guard;

    ploy<i_shape> Empty;
    REQUIRE_THROWS_AS(ployCast<circle>(Empty), bad_ploy_access);
    REQUIRE(GObserved.find("ployCast") != std::string::npos);
    REQUIRE_THROWS_AS(ployCastPtr<circle>(Empty), bad_ploy_access);

    ploy<i_shape> Shape = circle{};
    REQUIRE_THROWS_AS(ployCast<square>(Shape), bad_ploy_cast);
    REQUIRE(GObserved.find("ployCast") != std::string::npos);

    // 空 ploy 的成员调用 -> bad_ploy_access（含消息）
    GObserved.clear();
    REQUIRE_THROWS_AS(Empty.area(), bad_ploy_access);
    REQUIRE(GObserved.find("ployCall") != std::string::npos);
}

// ───────────────────────── 接口继承 ─────────────────────────
struct i_named {
    template <typename Base>
    struct Interface : Base {
        std::string name() const {
            return pebble::foundation::ployCall<0>(*this);
        }
    };

    template <typename Ty>
    using Members = ploy_members<&Ty::name>;
};

struct i_shape_named : ploy_extends<i_shape, i_named> {
    template <typename Base>
    struct Interface : Base {
        void rename(std::string NewName) {
            pebble::foundation::ployCall<0>(*this, std::move(NewName));
        }
    };

    template <typename Ty>
    using Members = ploy_members<&Ty::rename>;
};

struct named_circle : circle {
    std::string Name = "circle";

    std::string name() const { return Name; }
    void rename(std::string NewName) { Name = std::move(NewName); }
};

TEST_CASE("ploy: 接口继承（ploy_extends）") {
    ploy<i_shape_named> Shape = named_circle{};
    REQUIRE(Shape.area() == 300); // 经父接口 i_shape 分发
    REQUIRE(Shape.name() == "circle"); // 经父接口 i_named 分发
    Shape.rename("disk"); // 本接口成员
    REQUIRE(Shape.name() == "disk");

    // 兼容转换: ploy<i_shape_named> -> ploy<i_shape>（存储不动, vtable 重基）
    ploy<i_shape> Base = Shape;
    REQUIRE(Base.area() == 300);
    REQUIRE(ployType(Base) == typeid(named_circle));

    ploy<i_named> Named = Shape;
    REQUIRE(Named.name() == "disk");

    // 反向不可转换
    static_assert(!std::is_constructible_v<ploy<i_shape_named>, ploy<i_shape>>);
    static_assert(!std::is_assignable_v<ploy<i_shape_named>&, ploy<i_shape> const&>);
}

// ───────────────────────── 重载成员消歧（PloySig） ─────────────────────────
struct i_property {
    template <typename Base>
    struct Interface : Base {
        i32 property() const {
            return pebble::foundation::ployCall<0>(*this);
        }

        void property(i32 Value) {
            pebble::foundation::ployCall<1>(*this, Value);
        }
    };

    template <typename Ty>
    using Members = ploy_members<
        PloySig<i32() const>(&Ty::property),
        PloySig<void(i32)>(&Ty::property)>;
};

struct has_property {
    i32 Value = 7;

    i32 property() const { return Value; }
    void property(i32 InValue) { Value = InValue; }
};

// 自由函数指针消歧（PloySig 的第三形态）
i32 doubleOf(i32 Value) { return Value * 2; }

TEST_CASE("ploy: 重载成员消歧（PloySig）") {
    ploy<i_property> Property = has_property{};
    REQUIRE(Property.property() == 7);
    Property.property(68);
    REQUIRE(Property.property() == 68);

    auto Member = PloySig<i32(i32)>(&doubleOf);
    REQUIRE(Member == &doubleOf);
    REQUIRE(Member(21) == 42);
}

// ───────────────────────── 多接口分发（ploy_self + 自由函数绑定） ─────────────────────────
struct i_addable {
    template <typename Base>
    struct Interface : Base {
        friend ploy_self<Base>
        operator+(ploy_self<Base> const& Lhs, ploy_self<Base> const& Rhs) {
            return pebble::foundation::ployCall<0>(Lhs, Rhs);
        }
    };

    template <typename Ty>
    static auto doAdd(Ty const& Lhs, Ty const& Rhs) -> decltype(Lhs + Rhs) {
        return Lhs + Rhs;
    }

    template <typename Ty>
    using Members = ploy_members<&doAdd<Ty>>;
};

TEST_CASE("ploy: 多接口分发（ploy_self + 自由函数绑定）") {
    ploy<i_addable> A = 2;
    ploy<i_addable> B = 3;
    ploy<i_addable> C = A + B;
    REQUIRE(ployType(C) == typeid(i32));
    REQUIRE(ployCast<i32>(C) == 5);

    // 类型不匹配 -> 分发时经 ployCast 校验抛 bad_ploy_cast
    ploy<i_addable> D = 4.0;
    REQUIRE_THROWS_AS(A + D, bad_ploy_cast);

    // const 引用亦可
    ploy<i_addable> const& ConstA = A;
    ploy<i_addable> const& ConstB = B;
    ploy<i_addable> E = ConstA + ConstB;
    REQUIRE(ployCast<i32>(E) == 5);
}

// 绑定经 archetype_base 的兜底运算符推导返回类型 (decltype 得 bottom,
// 擦除签名中替换为 ploy), 覆盖 erased_ret_t 的另一条路径
struct i_scaled {
    template <typename Base>
    struct Interface : Base {
        ploy_self<Base> doubled() const {
            return pebble::foundation::ployCall<0>(*this);
        }
    };

    template <typename Ty>
    static auto doDouble(Ty const& Value) -> decltype(Value * 2) {
        return Value * 2;
    }

    template <typename Ty>
    using Members = ploy_members<&doDouble<Ty>>;
};

TEST_CASE("ploy: 多接口分发返回 ploy（decltype 绑定经兜底运算符推导）") {
    ploy<i_scaled> Value = 3;
    ploy<i_scaled> Doubled = Value.doubled();
    REQUIRE(ployType(Doubled) == typeid(i32));
    REQUIRE(ployCast<i32>(Doubled) == 6);
}

// ───────────────────────── 移动仅类型与不可拷贝接口 ─────────────────────────
struct move_only_holder {
    std::unique_ptr<i32> Pointer = std::make_unique<i32>(42);

    i32 value() const { return *Pointer; }
};

struct i_move_only {
    template <typename Base>
    struct Interface : Base {
        Interface() = default;
        Interface(Interface const &) = delete;
        Interface &operator=(Interface const &) = delete;

        i32 value() const {
            return pebble::foundation::ployCall<0>(*this);
        }
    };

    template <typename Ty>
    using Members = ploy_members<&Ty::value>;
};

TEST_CASE("ploy: 移动仅存储类型（unique_ptr 成员）") {
    static_assert(!std::is_copy_constructible_v<move_only_holder>);

    ploy<i_move_only> Value = move_only_holder{};
    REQUIRE(Value.value() == 42);

    ploy<i_move_only> Moved = std::move(Value);
    REQUIRE(Moved.value() == 42);
    REQUIRE(Value.isEmpty());
}

TEST_CASE("ploy: 不可拷贝接口（删除 Interface 拷贝即禁止拷贝 ploy）") {
    static_assert(!std::is_copy_constructible_v<ploy<i_move_only>>);
    static_assert(!std::is_copy_assignable_v<ploy<i_move_only>>);
    static_assert(std::is_nothrow_move_constructible_v<ploy<i_move_only>>);
    static_assert(std::is_nothrow_move_assignable_v<ploy<i_move_only>>);

    ploy<i_move_only> Value = move_only_holder{};
    REQUIRE(Value.value() == 42);
    ploy<i_move_only> Moved = std::move(Value);
    REQUIRE(Moved.value() == 42);
    REQUIRE(Value.isEmpty());
}

// ───────────────────────── 生命周期计数平衡 ─────────────────────────
struct i_value {
    template <typename Base>
    struct Interface : Base {
        i32 value() const {
            return pebble::foundation::ployCall<0>(*this);
        }
    };

    template <typename Ty>
    using Members = ploy_members<&Ty::value>;
};

struct counted_small { // 原地存储
    inline static i32 GLive = 0;

    i32 Value = 1;

    counted_small() { ++GLive; }
    counted_small(counted_small const &Other) : Value(Other.Value) { ++GLive; }
    counted_small(counted_small &&Other) noexcept : Value(Other.Value) { ++GLive; }
    ~counted_small() { --GLive; }

    i32 value() const { return Value; }
};

struct counted_big { // 堆存储
    inline static i32 GLive = 0;

    char Padding[64]{};
    i32 Value = 2;

    counted_big() { ++GLive; }
    counted_big(counted_big const &Other) : Value(Other.Value) { ++GLive; }
    counted_big(counted_big &&Other) noexcept : Value(Other.Value) { ++GLive; }
    ~counted_big() { --GLive; }

    i32 value() const { return Value; }
};

TEST_CASE("ploy: 生命周期计数平衡（原地与堆路径无泄漏）") {
    counted_small::GLive = 0;
    counted_big::GLive = 0;

    {
        ploy<i_value> Small = counted_small{};
        REQUIRE(counted_small::GLive == 1);

        ploy<i_value> SmallCopy = Small;
        REQUIRE(counted_small::GLive == 2);

        SmallCopy = counted_small{}; // 覆盖: 旧值析构 + 新值构造
        REQUIRE(counted_small::GLive == 2);

        ploy<i_value> SmallMoved = std::move(Small);
        REQUIRE(counted_small::GLive == 2);

        ploy<i_value> Big = counted_big{};
        REQUIRE(counted_big::GLive == 1);
        ploy<i_value> BigCopy = Big;
        REQUIRE(counted_big::GLive == 2);
        BigCopy.reset();
        REQUIRE(counted_big::GLive == 1);
        Big = counted_small{}; // 堆 -> 原地覆盖
        REQUIRE(counted_big::GLive == 0);
        REQUIRE(counted_small::GLive == 3);
    }
    REQUIRE(counted_small::GLive == 0);
    REQUIRE(counted_big::GLive == 0);
}

// ───────────────────────── 空 ploy 的分发安全 ─────────────────────────
TEST_CASE("ploy: 空 ploy 经引擎异常系统抛 bad_ploy_access") {
    ploy<i_shape> Empty;
    REQUIRE_THROWS_AS(Empty.area(), bad_ploy_access);
    REQUIRE_THROWS_AS(Empty.scale(1), bad_ploy_access);
}

} // namespace

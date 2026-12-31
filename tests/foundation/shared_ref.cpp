//
// Created by Lzorn on 2026/12/31.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/utilities/shared_ref.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <utility>

using pebble::foundation::bad_shared_ref;
using pebble::foundation::makeSharedRef;
using pebble::foundation::shared_ref;
using pebble::foundation::weak_ref;

namespace {

struct Base {
    virtual ~Base() = default;
    virtual i32 kind() const { return 1; }
};

struct Derived final : Base {
    i32 kind() const override { return 2; }
};

struct MemberHolder {
    i32 Member = 7;
};

struct Counted {
    inline static i32 GConstructed = 0;
    inline static i32 GDestroyed   = 0;

    Counted() { ++GConstructed; }
    ~Counted() { ++GDestroyed; }
};

// ─────────── 类型性质（编译期约束） ───────────
static_assert(std::is_nothrow_move_constructible_v<shared_ref<int>>);
static_assert(std::is_nothrow_move_assignable_v<shared_ref<int>>);
static_assert(std::is_copy_constructible_v<shared_ref<int>>);
static_assert(std::is_convertible_v<shared_ref<Derived>, shared_ref<Base>>);
static_assert(!std::is_convertible_v<shared_ref<Base>, shared_ref<Derived>>);
static_assert(std::is_nothrow_constructible_v<weak_ref<int>, const shared_ref<int>&>);
static_assert(std::is_convertible_v<weak_ref<Derived>, weak_ref<Base>>);
static_assert(std::is_convertible_v<const shared_ref<Derived>&, weak_ref<Base>>);

TEST_CASE("shared_ref: 基本构造与访问") {
    auto ref = makeSharedRef<std::string>(3, 'x');
    REQUIRE(*ref == "xxx");
    REQUIRE(ref->size() == 3);
    REQUIRE(ref.get() != nullptr);
    REQUIRE(ref.use_count() == 1);
    REQUIRE(static_cast<bool>(ref));

    shared_ref<std::string> fromValue(std::string("value"));
    REQUIRE(*fromValue == "value");

    auto sp = std::make_shared<int>(42);
    {
        shared_ref<int> r(sp);
        REQUIRE(sp.use_count() == 2);
        REQUIRE(r.use_count() == 2);
        REQUIRE(*r == 42);
    }
    REQUIRE(sp.use_count() == 1);
}

TEST_CASE("shared_ref: 空指针一律拒绝") {
    std::shared_ptr<int> NullSp;
    REQUIRE_THROWS_AS(shared_ref<int>(NullSp), bad_shared_ref);
    REQUIRE_THROWS_AS(shared_ref<int>(static_cast<int*>(nullptr)), bad_shared_ref);
    REQUIRE_THROWS_AS(shared_ref<int>(std::unique_ptr<int>()), bad_shared_ref);

    auto ref = makeSharedRef<int>(1);
    REQUIRE_THROWS_AS(ref = std::shared_ptr<int>(), bad_shared_ref);
    REQUIRE_THROWS_AS(ref.reset(std::shared_ptr<int>()), bad_shared_ref);
    REQUIRE_THROWS_AS(ref = std::unique_ptr<int>(), bad_shared_ref);
    REQUIRE_THROWS_AS(ref.reset(std::unique_ptr<int>()), bad_shared_ref);
    REQUIRE_THROWS_AS(ref.reset(static_cast<int*>(nullptr)), bad_shared_ref);
    REQUIRE(*ref == 1); // 失败赋值后保持原值（强异常保证）
}

TEST_CASE("shared_ref: unique_ptr 接管（含自定义 deleter 与上转型）") {
    shared_ref<Counted> r(std::make_unique<Counted>());
    REQUIRE(Counted::GConstructed == 1);
    REQUIRE(r.use_count() == 1);

    // 自定义 deleter
    bool deleted = false;
    {
        auto d = [&deleted](Counted* p) { deleted = true; delete p; };
        shared_ref<Counted> r2(std::unique_ptr<Counted, decltype(d)>(new Counted(), d));
        REQUIRE(r2.use_count() == 1);
    }
    REQUIRE(deleted);

    // 上转型：unique_ptr<Derived> → shared_ref<Base>
    shared_ref<Base> b(std::make_unique<Derived>());
    REQUIRE(b->kind() == 2);

    // C++23: operator=(unique_ptr&&) 与 reset(unique_ptr)
    shared_ref<Base> b2(std::make_unique<Base>());
    b2 = std::make_unique<Derived>();
    REQUIRE(b2->kind() == 2);
    b2.reset(std::make_unique<Base>());
    REQUIRE(b2->kind() == 1);
}

TEST_CASE("shared_ref: 转换与 aliasing 构造") {
    auto derived = makeSharedRef<Derived>();

    shared_ref<Base> copy(derived);
    shared_ref<Base> moved(std::move(derived));
    REQUIRE(copy.use_count() == 2);
    REQUIRE(moved.use_count() == 2);
    REQUIRE(copy->kind() == 2);

    // aliasing：共享控制块，指向成员
    auto holder = makeSharedRef<MemberHolder>();
    shared_ref<int> memberAlias(holder, &holder->Member);
    REQUIRE(*memberAlias == 7);
    REQUIRE(memberAlias.use_count() == holder.use_count());
    REQUIRE(memberAlias.get() == &holder->Member);

    // aliasing 自 shared_ptr
    auto sp = std::make_shared<MemberHolder>();
    shared_ref<int> memberAlias2(sp, &sp->Member);
    REQUIRE(sp.use_count() == 2);

    // 空别名指针拒绝
    REQUIRE_THROWS_AS(shared_ref<int>(holder, static_cast<int*>(nullptr)), bad_shared_ref);
    REQUIRE_THROWS_AS(shared_ref<int>(std::shared_ptr<MemberHolder>(), &sp->Member), bad_shared_ref);
}

TEST_CASE("shared_ref: weak_ptr / weak_ref 构造") {
    auto sp = std::make_shared<Derived>();
    std::weak_ptr<Derived> wp = sp;

    shared_ref<Base> b(wp);
    REQUIRE(b->kind() == 2);
    REQUIRE(sp.use_count() == 2);

    weak_ref<Derived> wr(sp);
    shared_ref<Base> b2(wr);
    REQUIRE(sp.use_count() == 3);

    // 过期 → std::bad_weak_ptr（与 std::shared_ptr(weak_ptr) 一致）
    auto sp2 = std::make_shared<int>(1);
    std::weak_ptr<int> wp2 = sp2;
    sp2.reset();
    REQUIRE_THROWS_AS(shared_ref<int>(wp2), std::bad_weak_ptr);

    weak_ref<int> expiredRef;
    REQUIRE_THROWS_AS(shared_ref<int>(expiredRef), std::bad_weak_ptr);
}

TEST_CASE("shared_ref: toSharedPtr 与控制块共享") {
    auto ref = makeSharedRef<int>(5);
    std::shared_ptr<int> sp  = ref; // 隐式转换
    std::shared_ptr<int> sp2 = ref.toSharedPtr();
    REQUIRE(sp.get() == ref.get());
    REQUIRE(sp2.get() == ref.get());
    REQUIRE(ref.use_count() == 3);
    sp2.reset();
    REQUIRE(ref.use_count() == 2);
}

TEST_CASE("shared_ref: 赋值与 reset") {
    auto ref = makeSharedRef<int>(1);
    ref = std::make_shared<int>(2); // operator=(shared_ptr)
    REQUIRE(*ref == 2);
    ref.reset(std::make_shared<int>(3));
    REQUIRE(*ref == 3);
    ref.reset(new int(4)); // reset(T*)
    REQUIRE(*ref == 4);
}

TEST_CASE("shared_ref: 比较运算符") {
    auto a = makeSharedRef<int>(1);
    auto b = makeSharedRef<int>(1);
    auto c = a;

    REQUIRE(a == c);
    REQUIRE(a != b);
    REQUIRE((a <=> c) == 0);
    REQUIRE((a <=> b) != 0);

    std::shared_ptr<int> sp = a.toSharedPtr();
    REQUIRE(a == sp);
    REQUIRE(sp == a);
    REQUIRE((a <=> sp) == 0);
    REQUIRE((sp <=> a) == 0);

    REQUIRE(a != nullptr);
    REQUIRE(nullptr != a);
    REQUIRE((a <=> nullptr) > 0);
    REQUIRE((nullptr <=> a) < 0);
}

TEST_CASE("shared_ref: 指针类型转换") {
    auto derived = makeSharedRef<Derived>();

    shared_ref<Base> b1 = pebble::foundation::static_pointer_cast<Base>(derived);
    REQUIRE(b1->kind() == 2);

    auto c = pebble::foundation::const_pointer_cast<const Derived>(derived);
    static_assert(std::same_as<decltype(c), shared_ref<const Derived>>);
    REQUIRE(c->kind() == 2);

    std::shared_ptr<Derived> d = pebble::foundation::dynamic_pointer_cast<Derived>(b1);
    REQUIRE(d != nullptr);

    struct Packed { i64 X; };
    auto packed = makeSharedRef<Packed>();
    auto bytes  = pebble::foundation::reinterpret_pointer_cast<std::byte>(packed);
    REQUIRE(bytes.get() == reinterpret_cast<std::byte*>(packed.get()));
}

TEST_CASE("shared_ref: owner_before") {
    auto a  = makeSharedRef<int>(1);
    auto a2 = a;
    auto b  = makeSharedRef<int>(1);
    std::shared_ptr<int> sp = a.toSharedPtr();
    std::weak_ptr<int> wp   = sp;
    weak_ref<int> w         = a;

    REQUIRE_FALSE((a.owner_before(a2) || a2.owner_before(a))); // 同控制块：互不先行
    REQUIRE(a.owner_before(b) != b.owner_before(a));         // 不同控制块：严格序

    REQUIRE_FALSE(a.owner_before(sp));
    REQUIRE_FALSE(a.owner_before(wp));
    REQUIRE_FALSE(a.owner_before(w));
    REQUIRE_FALSE(w.owner_before(a));
    REQUIRE_FALSE(w.owner_before(sp));
    REQUIRE_FALSE(w.owner_before(wp));
    REQUIRE(w.owner_before(b) != b.owner_before(w));
}

TEST_CASE("shared_ref: swap") {
    auto a  = makeSharedRef<int>(1);
    auto b  = makeSharedRef<int>(2);
    auto pa = a.get();
    auto pb = b.get();

    a.swap(b);
    REQUIRE(a.get() == pb);
    REQUIRE(b.get() == pa);

    swap(a, b); // 自由函数（ADL）
    REQUIRE(a.get() == pa);
    REQUIRE(b.get() == pb);

    std::swap(a, b);
    REQUIRE(a.get() == pb);
    REQUIRE(b.get() == pa);
}

TEST_CASE("weak_ref: 观察器与生命周期") {
    weak_ref<int> empty;
    REQUIRE(empty.expired());
    REQUIRE(empty.use_count() == 0);
    REQUIRE(empty.lock() == nullptr);
    REQUIRE_FALSE(empty.isLockRef().has_value());

    auto ref = makeSharedRef<int>(9);
    weak_ref<int> w = ref;
    REQUIRE_FALSE(w.expired());
    REQUIRE(w.use_count() == 1);

    if (auto locked = w.isLockRef()) {
        REQUIRE(**locked == 9);
    } else {
        FAIL("isLockRef 应返回有效 shared_ref");
    }

    ref.reset(std::make_shared<int>(10)); // 新控制块替换旧块 → 旧块析构 → w 过期
    REQUIRE(w.expired());
    REQUIRE(w.use_count() == 0);
}

TEST_CASE("weak_ref: 转换构造与赋值") {
    auto derived = makeSharedRef<Derived>();

    weak_ref<Base> wb(derived); // shared_ref<Derived> → weak_ref<Base>
    REQUIRE(wb.use_count() == 1);

    std::shared_ptr<Derived> sp = std::make_shared<Derived>();
    weak_ref<Base> wb2(sp); // shared_ptr<Derived> → weak_ref<Base>
    REQUIRE(wb2.use_count() == 1);

    std::weak_ptr<Derived> wp = sp;
    weak_ref<Base> wb3(wp); // weak_ptr<Derived> → weak_ref<Base>
    REQUIRE(wb3.use_count() == 1);

    weak_ref<Derived> wd(sp);
    weak_ref<Base> wb4(wd);            // weak_ref<Derived> → weak_ref<Base>
    weak_ref<Base> wb5(std::move(wd)); // 转换移动
    REQUIRE(wb4.use_count() == 1);
    REQUIRE(wb5.use_count() == 1);

    weak_ref<Base> assign;
    assign = derived; // operator=(const shared_ref<U>&)
    REQUIRE(assign.use_count() == 1);
    assign = wb4; // operator=(const weak_ref<U>&)
    REQUIRE(assign.use_count() == 1);
    REQUIRE_FALSE(assign.owner_before(wb4));
    REQUIRE_FALSE(wb4.owner_before(assign));
}

TEST_CASE("weak_ref: swap 与 reset") {
    auto r1 = makeSharedRef<int>(1);
    auto r2 = makeSharedRef<int>(2);
    weak_ref<int> w1 = r1;
    weak_ref<int> w2 = r2;

    w1.swap(w2);
    REQUIRE(w1.lock().get() == r2.get());
    REQUIRE(w2.lock().get() == r1.get());

    swap(w1, w2); // 自由 swap
    REQUIRE(w1.lock().get() == r1.get());
    REQUIRE(w2.lock().get() == r2.get());

    w1.reset();
    REQUIRE(w1.expired());
}

TEST_CASE("enable_shared_ref_from_this") {
    struct Self : pebble::foundation::enable_shared_ref_from_this<Self> {
        i32 V = 0;
    };

    auto ref = makeSharedRef<Self>();
    ref->V = 11;
    shared_ref<Self> again = ref->shared_from_this();
    REQUIRE(again.get() == ref.get());

    weak_ref<Self> w = ref->weak_from_this();
    REQUIRE_FALSE(w.expired());

    const Self* cself = ref.get();
    shared_ref<const Self> cagain = cself->shared_from_this();
    REQUIRE(cagain.get() == ref.get());

    // 未由 shared 管理时 → std::bad_weak_ptr（与标准一致）
    Self stack;
    REQUIRE_THROWS_AS(stack.shared_from_this(), std::bad_weak_ptr);
}

TEST_CASE("std::hash 支持") {
    auto r1     = makeSharedRef<int>(1);
    auto r1copy = r1;
    auto r2     = makeSharedRef<int>(1);

    std::unordered_set<shared_ref<int>> set;
    set.insert(r1);
    set.insert(r1copy);
    set.insert(r2);
    REQUIRE(set.size() == 2); // r1 与 r1copy 同指针 → 同一哈希槽

    std::hash<shared_ref<int>> h;
    REQUIRE(h(r1) == h(r1copy));
}

TEST_CASE("CTAD 推导指引") {
    std::shared_ptr<Derived> sp = std::make_shared<Derived>();

    shared_ref a(sp);
    static_assert(std::same_as<decltype(a), shared_ref<Derived>>);

    shared_ref b(std::make_unique<Derived>());
    static_assert(std::same_as<decltype(b), shared_ref<Derived>>);

    shared_ref c(new Derived);
    static_assert(std::same_as<decltype(c), shared_ref<Derived>>);

    std::weak_ptr<Derived> wp = sp;
    shared_ref d(wp);
    static_assert(std::same_as<decltype(d), shared_ref<Derived>>);

    weak_ref<Derived> wr(sp);
    shared_ref e(wr);
    static_assert(std::same_as<decltype(e), shared_ref<Derived>>);

    weak_ref f(sp);
    static_assert(std::same_as<decltype(f), weak_ref<Derived>>);

    weak_ref g(wr);
    static_assert(std::same_as<decltype(g), weak_ref<Derived>>);
}

} // namespace

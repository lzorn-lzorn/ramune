//
// Created by Lzorn on 2026/12/31.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/utilities/intrusive_ptr.hpp>

#include <cstddef>
#include <functional>
#include <stdexcept>
#include <thread>
#include <type_traits>

using pebble::foundation::intrusive_ptr;
using pebble::foundation::intrusive_ref_counter;
using pebble::foundation::intrusive_ref_countable;

namespace {

struct widget : intrusive_ref_counter<widget> {
    inline static i32 GDeleted = 0;

    i32 Value;

    explicit widget(i32 InValue)
        : Value(InValue) {
    }

    ~widget() {
        ++GDeleted;
    }
};

struct other_widget : intrusive_ref_counter<other_widget> {
    i32 Value = 0;
};

// ─────────── 类型性质(编译期约束) ───────────
static_assert(intrusive_ref_countable<widget>);
static_assert(!intrusive_ref_countable<int>);
static_assert(std::is_nothrow_move_constructible_v<intrusive_ptr<widget>>);
static_assert(sizeof(intrusive_ptr<widget>) == sizeof(widget *));

TEST_CASE("intrusive_ptr: 基本计数与析构") {
    widget::GDeleted = 0;
    {
        intrusive_ptr P(new widget(1)); // 接管并 +1
        REQUIRE(P.get() != nullptr);
        REQUIRE(P->use_count() == 1);
        REQUIRE((*P).Value == 1);

        auto Q = P; // 拷贝 +1
        REQUIRE(Q->use_count() == 2);

        auto R = std::move(P); // 移动 +0
        REQUIRE(P.get() == nullptr);
        REQUIRE(R->use_count() == 2);
    } // R/Q 析构: -1 归零 -> delete
    REQUIRE(widget::GDeleted == 1);
}

TEST_CASE("intrusive_ptr: detach/reset/swap") {
    widget::GDeleted = 0;
    {
        intrusive_ptr P(new widget(5)); // +1
        intrusive_ptr Q(new widget(6)); // +1
        P.swap(Q);
        REQUIRE(P->Value == 6);
        REQUIRE(Q->Value == 5);

        widget *Raw = Q.detach(); // 交出裸指针, 该引用随之移交, 不销毁
        REQUIRE(Q.get() == nullptr);
        REQUIRE(Raw->Value == 5);
        Q.reset(Raw, false); // 重新接管(不 +1)
        REQUIRE(Q->use_count() == 1);

        auto R = Q; // +1
        REQUIRE(R->use_count() == 2);
        R.reset(); // -1
        REQUIRE(Q->use_count() == 1);
    } // P/Q 析构: 各归零删除一次
    REQUIRE(widget::GDeleted == 2);
}

TEST_CASE("intrusive_ptr: 空指针解引用抛 std::logic_error") {
    intrusive_ptr<widget> Empty;
    REQUIRE_THROWS_AS(*Empty, std::logic_error);
    REQUIRE_THROWS_AS(Empty.operator->(), std::logic_error);

    intrusive_ptr<widget> W(new widget(7));
    REQUIRE(W->Value == 7); // 非空路径正常解引用
    REQUIRE((*W).Value == 7);
}

TEST_CASE("intrusive_ptr: 转换构造与指针转换") {
    struct base;
    struct derived;

    struct base : intrusive_ref_counter<derived> {
        virtual ~base() = default;
        virtual i32 kind() const {
            return 1;
        }
    };

    struct derived final : base {
        i32 kind() const override {
            return 2;
        }
    };

    struct unrelated : base {
        i32 kind() const override {
            return 3;
        }
    };

    intrusive_ptr<derived> P(new derived()); // +1
    intrusive_ptr<base> B = P;               // 转换构造: +1
    REQUIRE(B->use_count() == 2);
    REQUIRE(B->kind() == 2);

    auto D = pebble::foundation::dynamic_pointer_cast<derived>(B);
    REQUIRE(D != nullptr);
    REQUIRE(D->use_count() == 3);

    auto B2 = pebble::foundation::static_pointer_cast<base>(D);
    REQUIRE(B2->use_count() == 4);

    auto C2 = pebble::foundation::const_pointer_cast<derived const>(D);
    REQUIRE(C2->use_count() == 5);
    static_assert(std::same_as<decltype(C2), intrusive_ptr<derived const>>);

    auto Fail = pebble::foundation::dynamic_pointer_cast<unrelated>(B);
    REQUIRE(Fail.get() == nullptr); // 转换失败返回空, 不抛异常
}

TEST_CASE("intrusive_ptr: 非线程安全计数器") {
    struct single : intrusive_ref_counter<single, false> {
        i32 Value = 0;
    };

    auto *Raw = new single();
    {
        intrusive_ptr<single> P(Raw); // +1
        auto Q = P;                   // +1
        REQUIRE(Raw->use_count() == 2);
    } // Q -> 1; P -> 0 归零 -> delete
}

TEST_CASE("intrusive_ptr: 线程安全计数器跨线程共享") {
    widget::GDeleted = 0;
    auto *Raw = new widget(9);
    {
        intrusive_ptr<widget> P(Raw); // +1
        // 拷贝到线程: +1; 线程内仅观察计数
        std::thread T([P] {
            REQUIRE(P->use_count() >= 2);
            REQUIRE(P->Value == 9);
        });
        T.join();
        REQUIRE(Raw->use_count() == 1);

        auto Q = P; // +1
        REQUIRE(Q->use_count() == 2);
    } // Q -> 1; P -> 0 归零 -> delete
    REQUIRE(widget::GDeleted == 1);
}

TEST_CASE("intrusive_ptr: 比较运算符") {
    widget::GDeleted = 0;
    {
        intrusive_ptr P(new widget(1));
        auto Q = P;
        intrusive_ptr<widget> Empty;

        REQUIRE(P == Q);
        REQUIRE(P != Empty);
        REQUIRE((P <=> Q) == 0);
        REQUIRE((P <=> Empty) != 0);

        REQUIRE(P != nullptr);
        REQUIRE(nullptr != P);
        REQUIRE(Empty == nullptr);
        REQUIRE(nullptr == Empty);
        REQUIRE((P <=> nullptr) > 0);
        REQUIRE((nullptr <=> P) < 0);

        REQUIRE(P == P.get()); // 与裸指针比较
        REQUIRE(P.get() == Q);

        REQUIRE(static_cast<bool>(P));
        REQUIRE_FALSE(static_cast<bool>(Empty));
    }
    REQUIRE(widget::GDeleted == 1);
}

TEST_CASE("intrusive_ptr: std::hash 与 CTAD") {
    widget::GDeleted = 0;
    {
        intrusive_ptr P(new widget(3)); // CTAD: Ty = widget
        static_assert(std::same_as<decltype(P), intrusive_ptr<widget>>);

        std::hash<intrusive_ptr<widget>> H;
        REQUIRE(H(P) == std::hash<widget *>{}(P.get()));
    }
    REQUIRE(widget::GDeleted == 1);
}

TEST_CASE("intrusive_ptr: 空指针构造与赋值合法(对齐 Boost)") {
    intrusive_ptr<other_widget> P;                 // 空
    P = static_cast<other_widget *>(nullptr);      // 赋空合法
    P.reset();                                     // 幂等
    REQUIRE_FALSE(static_cast<bool>(P));
    REQUIRE(P == nullptr);
}

} // namespace

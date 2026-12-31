//
// Created by Lzorn on 2026/12/31.
//

#include <catch2/catch_test_macros.hpp>

#include <pebble/foundation/containers/intrusive/intrusive_rbtree.hpp>

#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace pf = pebble::foundation;

namespace {

struct node : pf::rb_node_base {
    i32 Key;

    explicit node(i32 InKey)
        : Key(InKey) {
    }
};

struct key_of {
    i32 const &operator()(node const &N) const noexcept {
        return N.Key;
    }
};

struct cmp {
    bool operator()(i32 const &Lhs, i32 const &Rhs) const noexcept {
        return Lhs < Rhs;
    }
};

struct throwing_cmp {
    static inline i32 Limit = -1;

    bool operator()(i32 const &Lhs, i32 const &Rhs) const {
        if (Lhs == Limit || Rhs == Limit) {
            throw std::runtime_error("boom");
        }
        return Lhs < Rhs;
    }
};

using tree = pf::intrusive_rbtree<node, cmp, key_of, true>;
using slow_tree = pf::intrusive_rbtree<node, cmp, key_of, false>;
using throwing_tree = pf::intrusive_rbtree<node, throwing_cmp, key_of, true>;

} // namespace

TEST_CASE("intrusive_rbtree: 基本插入/迭代/查找/删除") {
    node Ns[7] = {node{4}, node{2}, node{6}, node{1}, node{3}, node{5}, node{7}};
    tree T;
    REQUIRE(T.empty());

    for (node &N : Ns) {
        auto [It, Ok] = T.insert(N);
        REQUIRE(Ok);
        REQUIRE(It->Key == N.Key);
    }
    REQUIRE(T.size() == 7);
    REQUIRE(T.validate());

    // 重复键被拒绝
    node Dup{4};
    auto [It, Ok] = T.insert(Dup);
    REQUIRE_FALSE(Ok);
    REQUIRE(It->Key == 4);
    REQUIRE(T.size() == 7);
    REQUIRE_FALSE(Dup.isLinked());

    // 有序迭代
    i32 Prev = 0;
    for (node &N : T) {
        REQUIRE(N.Key > Prev);
        Prev = N.Key;
    }
    REQUIRE(Prev == 7);

    // 反向迭代
    Prev = 8;
    for (auto It = T.rbegin(); It != T.rend(); ++It) {
        REQUIRE(It->Key < Prev);
        Prev = It->Key;
    }
    REQUIRE(Prev == 1);

    // 查找族
    REQUIRE(T.find(5)->Key == 5);
    REQUIRE(T.find(8) == T.end());
    REQUIRE(T.count(3) == 1);
    REQUIRE(T.count(9) == 0);
    REQUIRE(T.contains(7));
    REQUIRE_FALSE(T.contains(0));
    REQUIRE(T.lowerBound(3)->Key == 3);
    REQUIRE(T.lowerBound(8) == T.end());
    REQUIRE(T.upperBound(6)->Key == 7);
    REQUIRE(T.upperBound(7) == T.end());
    auto [Lo, Hi] = T.equalRange(5);
    REQUIRE(Lo->Key == 5);
    REQUIRE(Hi->Key == 6);

    // 逐节点删除并校验不变量
    for (i32 K : {4, 1, 7, 2, 6, 3, 5}) {
        auto It = T.find(K);
        REQUIRE(It != T.end());
        T.erase(It);
        REQUIRE(T.validate());
    }
    REQUIRE(T.empty());
    // 删除过的节点可直接再次插入
    for (node &N : Ns) {
        REQUIRE_FALSE(N.isLinked());
        REQUIRE(T.insert(N).second);
    }
    REQUIRE(T.size() == 7);
    REQUIRE(T.erase(4) == 1);
    REQUIRE(T.erase(4) == 0);
    REQUIRE(T.size() == 6);
}

TEST_CASE("intrusive_rbtree: swap 空树哨兵自引用(回归)") {
    tree A, B;
    A.swap(B);
    REQUIRE(A.begin() == A.end());
    REQUIRE(B.begin() == B.end());
    REQUIRE(A.validate());
    REQUIRE(B.validate());

    node Ns[3] = {node{2}, node{1}, node{3}};
    for (node &N : Ns) {
        A.insert(N);
    }
    A.swap(B);
    REQUIRE(A.empty());
    REQUIRE(A.begin() == A.end());
    REQUIRE(A.validate());
    REQUIRE(B.size() == 3);
    REQUIRE(B.validate());
    i32 Prev = 0;
    for (node &N : B) {
        REQUIRE(N.Key > Prev);
        Prev = N.Key;
    }

    // 再换回
    B.swap(A);
    REQUIRE(A.size() == 3);
    REQUIRE(B.empty());
    REQUIRE(B.validate());

    // 自交换安全
    A.swap(A);
    REQUIRE(A.size() == 3);
    REQUIRE(A.validate());
}

TEST_CASE("intrusive_rbtree: erase 边界(最小/最大/根/区间)") {
    node Ns[5] = {node{3}, node{1}, node{4}, node{2}, node{5}};
    tree T;
    for (node &N : Ns) {
        T.insert(N);
    }

    T.erase(T.find(1)); // 最小
    REQUIRE(T.validate());
    REQUIRE(T.begin()->Key == 2);
    T.erase(T.find(5)); // 最大
    REQUIRE(T.validate());
    REQUIRE(T.rbegin()->Key == 4);
    T.erase(T.find(3)); // 根(可能)
    REQUIRE(T.validate());

    REQUIRE(T.size() == 2);
    auto First = T.find(2);
    auto Last = T.find(4);
    auto Out = T.erase(First, Last); // [2,4) -> 删 2
    REQUIRE(Out->Key == 4);
    REQUIRE(T.size() == 1);
    REQUIRE(T.validate());

    T.erase(T.begin());
    REQUIRE(T.empty());
    REQUIRE(T.validate());
}

TEST_CASE("intrusive_rbtree: ConstantTimeSize=false 退化为遍历计数") {
    node Ns[4] = {node{10}, node{20}, node{30}, node{40}};
    slow_tree T;
    for (node &N : Ns) {
        T.insert(N);
    }
    REQUIRE(T.size() == 4);
    REQUIRE(T.validate());
    T.erase(T.find(20));
    REQUIRE(T.size() == 3);
    T.clear();
    REQUIRE(T.size() == 0);
    REQUIRE(T.empty());
}

TEST_CASE("intrusive_rbtree: clear_and_dispose 回调计数") {
    node Ns[3] = {node{1}, node{2}, node{3}};
    tree T;
    for (node &N : Ns) {
        T.insert(N);
    }
    i32 Disposed = 0;
    T.clear_and_dispose([&Disposed](node *N) {
        ++Disposed;
        REQUIRE_FALSE(N->isLinked());
    });
    REQUIRE(Disposed == 3);
    REQUIRE(T.empty());
    REQUIRE(T.validate());
}

TEST_CASE("intrusive_rbtree: 比较器异常传播与强保证") {
    throwing_tree T;
    node A{1}, B{2}, C{3};
    T.insert(A);
    T.insert(B);

    throwing_cmp::Limit = 3;
    REQUIRE_THROWS_AS(T.insert(C), std::runtime_error);
    throwing_cmp::Limit = -1;
    // 插入失败后树保持原样(强保证)
    REQUIRE(T.size() == 2);
    REQUIRE(T.validate());
    REQUIRE_FALSE(C.isLinked());

    throwing_cmp::Limit = 1;
    REQUIRE_THROWS_AS(T.find(3), std::runtime_error);
    throwing_cmp::Limit = -1;
    REQUIRE(T.validate());

    throwing_cmp::Limit = 2;
    REQUIRE_THROWS_AS(T.erase(2), std::runtime_error);
    throwing_cmp::Limit = -1;
    REQUIRE(T.size() == 2);
    REQUIRE(T.validate());
}

TEST_CASE("intrusive_rbtree: 容器比较运算符") {
    node L[3] = {node{1}, node{2}, node{3}};
    node R[3] = {node{1}, node{2}, node{4}};
    tree A, B;
    for (node &N : L) {
        A.insert(N);
    }
    for (node &N : R) {
        B.insert(N);
    }
    REQUIRE_FALSE(A == B);
    REQUIRE(A != B);
    REQUIRE(A < B);
    REQUIRE_FALSE(B < A);

    A.clear();
    B.clear();
    node M[3] = {node{1}, node{2}, node{3}};
    node N[3] = {node{1}, node{2}, node{3}};
    for (node &X : M) {
        A.insert(X);
    }
    for (node &X : N) {
        B.insert(X);
    }
    REQUIRE(A == B);
    REQUIRE_FALSE(A < B);
}

TEST_CASE("intrusive_rbtree: iterator/const_iterator 互操作") {
    node Ns[3] = {node{2}, node{1}, node{3}};
    tree T;
    for (node &N : Ns) {
        T.insert(N);
    }
    tree::const_iterator CIt = T.begin(); // 隐式转换
    REQUIRE(CIt->Key == 1);
    REQUIRE(CIt == T.cbegin());
    ++CIt;
    REQUIRE(CIt->Key == 2);

    // std::distance 与反向距离
    REQUIRE(std::distance(T.begin(), T.end()) == 3);
    REQUIRE(std::distance(T.rbegin(), T.rend()) == 3);

    // 带提示插入
    node Extra{4};
    auto It = T.insert(T.cbegin(), Extra);
    REQUIRE(It->Key == 4);
    REQUIRE(T.size() == 4);
}

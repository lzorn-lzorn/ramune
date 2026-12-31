#pragma once

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>

/**
 * @file intrusive_rbtree.hpp
 * @brief 侵入式红黑树: rb_node_base 节点基类 + intrusive_rbtree 容器。
 * @note 父指针与红/黑颜色打包进同一个指针大小的整数, 低 bit 存颜色(对齐
 *       boost::intrusive 的 compact 红黑节点表示); 因此要求指针至少 2 字节
 *       对齐(见文件尾 static_assert)。
 */
namespace pebble::foundation{

/**
 * @brief 侵入式红黑树节点基类。
 * @note 派生类对象地址即节点地址, 可直接 static_cast 到派生类型;
 *       颜色位与父指针共享存储, 因此 rb_node_base 必须至少 2 字节对齐。
 */
class rb_node_base {
public:
    static constexpr bool Red   = false; ///< 红色(颜色位 = 0)
    static constexpr bool Black = true;  ///< 黑色(颜色位 = 1)

    rb_node_base() = default;

    /**
     * @brief 拷贝构造: 副本为未链接状态(不复制任何链接关系, 与 boost hook 同款)。
     * @param Other 被忽略(副本不会继承源的链接关系)。
     * @note 副本需自行 insert; 这正是 Boost.Intrusive hook 的拷贝语义。
     */
    rb_node_base(rb_node_base const & /*Other*/) noexcept {
        reset();
    }

    /**
     * @brief 拷贝赋值: 空操作(与 boost hook 同款, 参数被忽略)。
     * @param Other 被忽略。
     * @return *this。
     */
    rb_node_base &operator=(rb_node_base const & /*Other*/) noexcept {
        return *this;
    }

    /**
     * @brief 返回父节点指针(已剥离颜色位)。
     * @return 父节点指针; 空树中的 header 或独立节点可能为 nullptr。
     */
    [[nodiscard]] rb_node_base *parent() const noexcept {
        return reinterpret_cast<rb_node_base *>(ParentColor & ~static_cast<uintptr_t>(1));
    }

    /** @brief 是否为黑色节点。 @return true 表示黑色。 */
    [[nodiscard]] bool isBlack() const noexcept {
        return (ParentColor & 1) != 0;
    }

    /** @brief 是否为红色节点。 @return true 表示红色。 */
    [[nodiscard]] bool isRed() const noexcept {
        return !isBlack();
    }

    /**
     * @brief 是否已链接进某棵树。
     * @return true 表示节点当前处于已链接状态(insert 的前置条件是未链接)。
     */
    [[nodiscard]] bool isLinked() const noexcept {
        return ParentColor != 0 || Left != nullptr || Right != nullptr;
    }

    /**
     * @brief 设置父节点, 同时保留颜色位不变。
     * @param Parent 新的父节点指针。
     * @note 只改写父指针高位, 颜色位(低 bit)原样保留。
     */
    void setParent(rb_node_base *Parent) noexcept {
        ParentColor = (ParentColor & static_cast<uintptr_t>(1)) |
                      reinterpret_cast<uintptr_t>(Parent);
    }

    /**
     * @brief 设置节点颜色, 同时保留父指针不变。
     * @param IsBlack true 表示黑色, false 表示红色。
     */
    void setColor(bool IsBlack) noexcept {
        ParentColor = (ParentColor & ~static_cast<uintptr_t>(1)) |
                      (IsBlack ? static_cast<uintptr_t>(1) : static_cast<uintptr_t>(0));
    }

    /**
     * @brief 将节点复位为干净、未链接、红色的可复用状态。
     * @note 清空 left/right 并把 parent+颜色归零, 供 erase/clear 后再次插入。
     */
    void reset() noexcept {
        Left        = nullptr;
        Right       = nullptr;
        ParentColor = 0;
    }

    rb_node_base *Left  = {nullptr}; ///< 左孩子
    rb_node_base *Right = {nullptr}; ///< 右孩子

private:
    uintptr_t ParentColor = 0; ///< 父指针 | 颜色位(低 1 bit)
};

static_assert(alignof(rb_node_base) >= 2, "pointer alignment must provide a free low bit for color");

namespace impl{

/**
 * @brief 判断节点是否为 header 哨兵。
 * @param Node 待判断的节点。
 * @return true 表示是 header 节点。
 * @note header 是唯一满足「红色且 parent(parent)==自身」的节点(树根恒为黑)。
 */
inline bool isHeader(rb_node_base const *Node) noexcept {
    rb_node_base const *Parent = Node->parent();
    return Node->isRed() && (!Parent || Parent->parent() == Node);
}

/**
 * @brief 返回中序后继。
 * @param Node 当前节点(可为 header 哨兵)。
 * @return 后继节点指针; 在 header 上调用返回 header 自身(即 end())。
 * @note 迭代语义与 boost::intrusive 一致: 最大元素的后继是 end()。
 */
template<typename NodePtr>
NodePtr successor(NodePtr Node) noexcept {
    if (isHeader(Node)) {
        return Node;
    }
    if (Node->Right) {
        Node = Node->Right;
        while (Node->Left) {
            Node = Node->Left;
        }
        return Node;
    }
    rb_node_base *Parent = Node->parent();
    while (Node == Parent->Right) {
        Node   = Parent;
        Parent = Parent->parent();
    }
    if (Node->Right != Parent) {
        Node = Parent;
    }
    return Node;
}

/**
 * @brief 返回中序前驱。
 * @param Node 当前节点(可为 header 哨兵)。
 * @return 前驱节点指针; 在 header 上调用返回最大元素。
 * @note 迭代语义与 boost::intrusive 一致: 最小元素的前驱是 end()(环形)。
 */
template<typename NodePtr>
NodePtr predecessor(NodePtr Node) noexcept {
    if (isHeader(Node)) {
        return Node->Right;
    }
    if (Node->Left) {
        Node = Node->Left;
        while (Node->Right) {
            Node = Node->Right;
        }
        return Node;
    }
    rb_node_base *Parent = Node->parent();
    while (Node == Parent->Left) {
        Node   = Parent;
        Parent = Parent->parent();
    }
    return Parent;
}

/**
 * @brief 默认的「键 == 值」提取器(未指定 KeyOfValue 时使用)。
 */
struct identity {
    template<typename Value>
    Value const &operator()(Value const &Item) const noexcept {
        return Item;
    }
};

/**
 * @brief 默认的透明比较器: 等价 std::less<> 的异构比较语义。
 * @note 保留显式实现以固定语义: 异构比较一律经 operator< 完成。
 */
struct transparent_less {
    template<typename Left, typename Right>
    bool operator()(Left const &Lhs, Right const &Rhs) const {
        return Lhs < Rhs;
    }
};

/**
 * @brief size 跟踪策略: ConstantTimeSize=true 时维护 O(1) size。
 */
template<bool ConstantTimeSize>
struct size_tracker;

template<>
struct size_tracker<true> {
    usize Size = 0;

    void increment() noexcept {
        ++Size;
    }

    void decrement() noexcept {
        --Size;
    }

    void reset() noexcept {
        Size = 0;
    }
};

template<>
struct size_tracker<false> {
    // 不维护 size: size() 退化为 O(n) 遍历计数。
    void increment() noexcept {
    }

    void decrement() noexcept {
    }

    void reset() noexcept {
    }
};

} // namespace impl

/**
 * @brief 侵入式红黑树: 键唯一、有序迭代, 语义对齐 std::set。
 * @tparam ValueType        节点类型(必须公开派生自 rb_node_base)。
 * @tparam CompareFn        键比较器(默认透明比较, 支持异构键查找)。
 * @tparam KeyOfValue       从值提取键的可调用对象(默认 identity)。
 * @tparam ConstantTimeSize true 时维护 O(1) size, 否则 size() 退化为 O(n)。
 * @note 容器不拥有节点; 插入会重置节点链接, 被 erase/clear 过的节点可直接再次插入;
 *       容器非线程安全。比较器/键提取器/释放器抛出的异常会原样向外传播(insert 提供
 *       强异常保证: 比较阶段不修改任何链接); 无异常构建下要求比较器与键提取器为
 *       noexcept 调用(static_assert 保证)。
 */
template<
    typename ValueType,
    typename CompareFn   = impl::transparent_less,
    typename KeyOfValue  = impl::identity,
    bool ConstantTimeSize = true
>
class intrusive_rbtree {
    static_assert(std::is_base_of_v<rb_node_base, ValueType>,
                  "intrusive_rbtree: ValueType must derive from rb_node_base");

public:
    // ---- 类型别名 ----
    using value_type      = ValueType;
    using key_type        = std::decay_t<std::invoke_result_t<KeyOfValue const &, ValueType const &> >;
    using size_type       = usize;
    using difference_type = ptrdiff_t;
    using key_compare     = CompareFn;
    using reference       = ValueType &;
    using const_reference = ValueType const &;
    using pointer         = ValueType *;
    using const_pointer   = ValueType const *;

    /**
     * @brief 值比较器: 先提取键再用 key_compare 比较。
     * @note 供 getValueCompare() 与 operator< 使用, 与透明键查找保持一致。
     */
    struct value_compare {
        CompareFn  Compare;
        KeyOfValue KeyOf;

        /**
         * @brief 先提取键再比较两值。
         * @param Lhs 左值。
         * @param Rhs 右值。
         * @return 等价于 key_compare(keyOf(Lhs), keyOf(Rhs))。
         */
        bool operator()(ValueType const &Lhs, ValueType const &Rhs) const {
#if !HAS_EXCEPTIONS
            static_assert(std::is_nothrow_invocable_v<CompareFn const &, key_type const &, key_type const &>,
                          "intrusive_rbtree: comparator must be nothrow-invocable when exceptions are disabled");
            static_assert(std::is_nothrow_invocable_v<KeyOfValue const &, ValueType const &>,
                          "intrusive_rbtree: KeyOfValue must be nothrow-invocable when exceptions are disabled");
#endif
            return Compare(KeyOf(Lhs), KeyOf(Rhs));
        }
    };

    template<bool IsConst>
    class iterator_t;
    using iterator               = iterator_t<false>;
    using const_iterator         = iterator_t<true>;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    // ---- 构造 ----

    /**
     * @brief 默认构造: 创建一棵空树。
     */
    intrusive_rbtree() noexcept(std::is_nothrow_default_constructible_v<CompareFn> &&
                                std::is_nothrow_default_constructible_v<KeyOfValue>) {
        initHeader();
    }

    /**
     * @brief 用指定比较器构造空树。
     * @param InCompare 比较器(决定排序方向与等价判定)。
     */
    explicit intrusive_rbtree(CompareFn InCompare)
        noexcept(std::is_nothrow_move_constructible_v<CompareFn>)
        : Compare(std::move(InCompare)) {
        initHeader();
    }

    /**
     * @brief 用指定比较器与键提取器构造空树。
     * @param InCompare 键比较器。
     * @param InKeyOf   从值提取键的可调用对象(用于透明键查找)。
     */
    intrusive_rbtree(CompareFn InCompare, KeyOfValue InKeyOf)
        noexcept(std::is_nothrow_move_constructible_v<CompareFn> &&
                 std::is_nothrow_move_constructible_v<KeyOfValue>)
        : Compare(std::move(InCompare)),
          KeyOf(std::move(InKeyOf)) {
        initHeader();
    }

    intrusive_rbtree(intrusive_rbtree const &) = delete;

    intrusive_rbtree(intrusive_rbtree &&) = delete;

    intrusive_rbtree &operator=(intrusive_rbtree const &) = delete;

    intrusive_rbtree &operator=(intrusive_rbtree &&) = delete;

    // ---- 容量 ----

    /** @brief 是否为空。 @return true 表示不含任何元素。 */
    [[nodiscard]] bool empty() const noexcept {
        return root() == nullptr;
    }

    /**
     * @brief 元素个数。
     * @return 当前树中元素数量。
     * @note ConstantTimeSize=false 时退化为 O(n) 遍历计数。
     */
    [[nodiscard]] size_type size() const noexcept {
        if constexpr (ConstantTimeSize) {
            return SizeTracker.Size;
        }
        else {
            size_type Count = 0;
            for (auto It = cbegin(); It != cend(); ++It) {
                ++Count;
            }
            return Count;
        }
    }

    // ---- 观察器 ----

    /**
     * @brief 返回键比较器(副本)。
     * @return 用于比较键的可调用对象。
     */
    [[nodiscard]] key_compare getKeyCompare() const
        noexcept(std::is_nothrow_copy_constructible_v<CompareFn>) {
        return Compare;
    }

    /**
     * @brief 返回值比较器(副本)。
     * @return 先提取键再比较的可调用对象。
     */
    [[nodiscard]] value_compare getValueCompare() const
        noexcept(std::is_nothrow_copy_constructible_v<CompareFn> &&
                 std::is_nothrow_copy_constructible_v<KeyOfValue>) {
        return value_compare{.Compare = Compare, .KeyOf = KeyOf};
    }

    // ---- 迭代器 ----

    /** @brief 指向最小元素。 */
    iterator begin() noexcept {
        return iterator(Header.Left);
    }

    /** @brief 指向最小元素(const)。 */
    const_iterator begin() const noexcept {
        return const_iterator(Header.Left);
    }

    /** @brief 指向最小元素(const)。 */
    const_iterator cbegin() const noexcept {
        return const_iterator(Header.Left);
    }

    /** @brief 尾后迭代器(header 哨兵)。 */
    iterator end() noexcept {
        return iterator(&Header);
    }

    /** @brief 尾后迭代器(const)。 */
    const_iterator end() const noexcept {
        return const_iterator(&Header);
    }

    /** @brief 尾后迭代器(const)。 */
    const_iterator cend() const noexcept {
        return const_iterator(&Header);
    }

    /** @brief 反向起始(指向最大元素)。 */
    reverse_iterator rbegin() noexcept {
        return reverse_iterator(end());
    }

    /** @brief 反向起始(const)。 */
    const_reverse_iterator rbegin() const noexcept {
        return const_reverse_iterator(end());
    }

    /** @brief 反向起始(const)。 */
    const_reverse_iterator crbegin() const noexcept {
        return const_reverse_iterator(cend());
    }

    /** @brief 反向尾后(指向最小元素之前)。 */
    reverse_iterator rend() noexcept {
        return reverse_iterator(begin());
    }

    /** @brief 反向尾后(const)。 */
    const_reverse_iterator rend() const noexcept {
        return const_reverse_iterator(begin());
    }

    /** @brief 反向尾后(const)。 */
    const_reverse_iterator crend() const noexcept {
        return const_reverse_iterator(cbegin());
    }

    // ---- 修改 ----

    /**
     * @brief 插入元素(键唯一)。
     * @param Value 待插入的节点(ValueType 派生自 rb_node_base)。
     * @return 插入成功返回 {迭代器, true}; 键已存在返回 {指向已有节点的迭代器, false}。
     * @note 前置: Value 必须处于未链接状态(debug 构建以 assert 拦截, 违反会损坏树结构);
     *       插入会重置节点链接, 被 erase/clear 过的节点可直接再次插入。异常保证:
     *       键比较阶段不修改任何链接(强保证), 比较器抛出的异常原样向外传播。
     */
    std::pair<iterator, bool> insert(ValueType &Value) {
        assert(!Value.isLinked());
        rb_node_base *Parent  = &Header;
        rb_node_base *Current = root();
        bool GoLeft           = false;

        while (Current) {
            Parent = Current;
            ValueType const &CurrentValue = *static_cast<ValueType const *>(Current);
            if (isLess(getKeyOf(Value), getKeyOf(CurrentValue))) {
                GoLeft  = true;
                Current = Current->Left;
            }
            else if (isLess(getKeyOf(CurrentValue), getKeyOf(Value))) {
                GoLeft  = false;
                Current = Current->Right;
            }
            else {
                return {iterator(Current), false};
            }
        }

        rb_node_base &Node = Value;
        Node.Left          = nullptr;
        Node.Right         = nullptr;
        Node.setParent(Parent);
        Node.setColor(rb_node_base::Red);

        if (Parent == &Header) {
            Header.setParent(&Node);
            Header.Left  = &Node;
            Header.Right = &Node;
        }
        else if (GoLeft) {
            Parent->Left = &Node;
            if (Header.Left == Parent) {
                Header.Left = &Node;
            }
        }
        else {
            Parent->Right = &Node;
            if (Header.Right == Parent) {
                Header.Right = &Node;
            }
        }

        insertFixup(&Node);
        SizeTracker.increment();
        return {iterator(&Node), true};
    }

    /**
     * @brief 带提示位置的插入。
     * @param Hint  插入位置提示(最佳努力, 当前忽略)。
     * @param Value 待插入的节点。
     * @return 指向新插入元素(或键已存在时的既有元素)的迭代器。
     */
    iterator insert(const_iterator Hint, ValueType &Value) {
        (void) Hint;
        return insert(Value).first;
    }

    /**
     * @brief 删除迭代器所指元素。
     * @param Pos 指向待删元素的迭代器。
     * @return 指向被删元素之后元素的迭代器。
     * @note 前置: Pos 必须可解引用(end() 为非法实参, debug 构建以 assert 拦截);
     *       只使指向被删节点的迭代器失效, 其余迭代器保持有效。
     */
    iterator erase(iterator Pos) noexcept {
        assert(Pos.Node != &Header);
        if (Pos.Node == &Header) {
            return Pos;
        }
        iterator Next         = Pos;
        ++Next;
        rb_node_base *Removed = eraseNode(Pos.Node);
        Removed->reset();
        SizeTracker.decrement();
        return Next;
    }

    /**
     * @brief 删除 const 迭代器所指元素(容器非 const 时可安全删除)。
     * @param Pos 指向待删元素的 const 迭代器。
     * @return 指向被删元素之后元素的迭代器。
     */
    iterator erase(const_iterator Pos) noexcept {
        return erase(iterator(const_cast<rb_node_base *>(Pos.Node)));
    }

    /**
     * @brief 删除 [First, Last) 区间内的所有元素。
     * @param First 区间起始迭代器。
     * @param Last  区间尾后迭代器。
     * @return 指向 Last 的迭代器。
     */
    iterator erase(const_iterator First, const_iterator Last) noexcept {
        while (First != Last) {
            First = erase(First);
        }
        return iterator(const_cast<rb_node_base *>(Last.Node));
    }

    /**
     * @brief 按键删除元素。
     * @tparam KeyType 待删除的键类型(异构: 可用裸键类型, 需透明比较器支持)。
     * @param Key 待删除的键。
     * @return 实际删除的元素个数(0 或 1)。
     */
    template<typename KeyType>
    size_type erase(KeyType const &Key) {
        iterator Found = find(Key);
        if (Found == end()) {
            return 0;
        }
        erase(Found);
        return 1;
    }

    /**
     * @brief 清空容器, 并将每个被移除节点复位为干净可复用状态。
     * @note 不调用析构, 节点所有权仍归调用方; 复杂度 O(n log n)。
     */
    void clear() noexcept {
        while (!empty()) {
            erase(begin());
        }
    }

    /**
     * @brief 清空容器, 并对每个元素依次调用 Fn(&node)。
     * @tparam Disposer 释放器类型。
     * @param Fn 释放器, 签名为 void(ValueType*)。
     * @note 回调顺序未指定; 用于需要由容器代为释放节点的场景; Fn 抛出的异常原样传播,
     *       但已擦除的节点不会再收到回调。
     */
    template<typename Disposer>
    void clear_and_dispose(Disposer Fn) {
        while (!empty()) {
            iterator It    = begin();
            ValueType *Value = &*It;
            erase(It);
            Fn(Value);
        }
    }

    /**
     * @brief 与另一棵树交换全部内容(含比较器与 size), O(1)。
     * @param Other 要交换的另一棵树。
     * @note 节点地址不变, 仅改挂到另一棵树的 header 上; 空树哨兵自引用一并正确交换。
     */
    void swap(intrusive_rbtree &Other) noexcept(std::is_nothrow_swappable_v<CompareFn> &&
                                                std::is_nothrow_swappable_v<KeyOfValue>) {
        rb_node_base *ThisRoot  = root();
        rb_node_base *OtherRoot = Other.root();

        std::swap(Header.Left, Other.Header.Left);
        std::swap(Header.Right, Other.Header.Right);

        Header.setParent(OtherRoot);
        Other.Header.setParent(ThisRoot);
        std::swap(SizeTracker, Other.SizeTracker);
        std::swap(Compare, Other.Compare);
        std::swap(KeyOf, Other.KeyOf);

        if (OtherRoot) {
            OtherRoot->setParent(&Header);
        }
        else {
            // Other 原为空: 交换后本树的 header 收到的是 Other 的自引用哨兵, 需改回指向自身。
            Header.Left  = &Header;
            Header.Right = &Header;
        }
        if (ThisRoot) {
            ThisRoot->setParent(&Other.Header);
        }
        else {
            Other.Header.Left  = &Other.Header;
            Other.Header.Right = &Other.Header;
        }
    }

    // ---- 查找(CompareFn 透明时支持异构) ----

    /**
     * @brief 查找键等于 Key 的元素。
     * @tparam KeyType 待查找的键类型(异构: 可用裸键类型)。
     * @param Key 待查找的键。
     * @return 指向匹配元素的迭代器; 未找到返回 end()。
     */
    template<typename KeyType>
    iterator find(KeyType const &Key) {
        return iterator(const_cast<rb_node_base *>(findNode(Key)));
    }

    /**
     * @brief 查找键等于 Key 的元素(const 版本)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 指向匹配元素的 const 迭代器; 未找到返回 end()。
     */
    template<typename KeyType>
    const_iterator find(KeyType const &Key) const {
        return const_iterator(findNode(Key));
    }

    /**
     * @brief 统计键等于 Key 的元素个数(键唯一, 故为 0 或 1)。
     * @tparam KeyType 待统计的键类型。
     * @param Key 待统计的键。
     * @return 0 或 1。
     */
    template<typename KeyType>
    size_type count(KeyType const &Key) const {
        return findNode(Key) == &Header ? 0 : 1;
    }

    /**
     * @brief 判断是否包含键等于 Key 的元素。
     * @tparam KeyType 待判断的键类型。
     * @param Key 待判断的键。
     * @return true 表示存在。
     */
    template<typename KeyType>
    bool contains(KeyType const &Key) const {
        return findNode(Key) != &Header;
    }

    /**
     * @brief 返回第一个「不小于 Key」的元素(下界)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 指向下界的迭代器; 无下界返回 end()。
     */
    template<typename KeyType>
    iterator lowerBound(KeyType const &Key) {
        return iterator(const_cast<rb_node_base *>(lowerNode(Key)));
    }

    /**
     * @brief 下界(const 版本)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 指向下界的 const 迭代器; 无下界返回 end()。
     */
    template<typename KeyType>
    const_iterator lowerBound(KeyType const &Key) const {
        return const_iterator(lowerNode(Key));
    }

    /**
     * @brief 返回第一个「大于 Key」的元素(上界)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 指向上界的迭代器; 无上界返回 end()。
     */
    template<typename KeyType>
    iterator upperBound(KeyType const &Key) {
        return iterator(const_cast<rb_node_base *>(upperNode(Key)));
    }

    /**
     * @brief 上界(const 版本)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 指向上界的 const 迭代器; 无上界返回 end()。
     */
    template<typename KeyType>
    const_iterator upperBound(KeyType const &Key) const {
        return const_iterator(upperNode(Key));
    }

    /**
     * @brief 返回键等于 Key 的区间 [下界, 上界)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 一对迭代器; 键唯一时区间最多含一个元素。
     */
    template<typename KeyType>
    std::pair<iterator, iterator> equalRange(KeyType const &Key) {
        return {
            iterator(const_cast<rb_node_base *>(lowerNode(Key))),
            iterator(const_cast<rb_node_base *>(upperNode(Key)))
        };
    }

    /**
     * @brief 等值区间(const 版本)。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 一对 const 迭代器。
     */
    template<typename KeyType>
    std::pair<const_iterator, const_iterator> equalRange(KeyType const &Key) const {
        return {const_iterator(lowerNode(Key)), const_iterator(upperNode(Key))};
    }

    // ---- 非成员比较(hidden friend) ----

    /**
     * @brief 判等: 两树大小相同且按序元素两两等价。
     * @param L 左树。
     * @param R 右树。
     * @return true 表示相等。
     * @note 等价判定用排序关系 !(a<b)&&!(b<a), 仅要求 operator<。
     */
    friend bool operator==(intrusive_rbtree const &L, intrusive_rbtree const &R) {
        if (L.size() != R.size()) {
            return false;
        }
        auto Li = L.begin();
        auto Ri = R.begin();
        for (auto Le = L.end(); Li != Le; ++Li, ++Ri) {
            // 等价关系: !(a<b) && !(b<a), 先提取键再比较。
            if (L.isLess(L.getKeyOf(*Li), L.getKeyOf(*Ri)) || L.isLess(L.getKeyOf(*Ri), L.getKeyOf(*Li))) {
                return false;
            }
        }
        return true;
    }

    /** @brief 不等比较。 */
    friend bool operator!=(intrusive_rbtree const &L, intrusive_rbtree const &R) {
        return !(L == R);
    }

    /** @brief 字典序小于比较。 */
    friend bool operator<(intrusive_rbtree const &L, intrusive_rbtree const &R) {
        return std::lexicographical_compare(L.begin(), L.end(), R.begin(), R.end(), L.getValueCompare());
    }

    /** @brief 大于比较。 */
    friend bool operator>(intrusive_rbtree const &L, intrusive_rbtree const &R) {
        return R < L;
    }

    /** @brief 小于等于比较。 */
    friend bool operator<=(intrusive_rbtree const &L, intrusive_rbtree const &R) {
        return !(R < L);
    }

    /** @brief 大于等于比较。 */
    friend bool operator>=(intrusive_rbtree const &L, intrusive_rbtree const &R) {
        return !(L < R);
    }

    // ---- 迭代器 ----

    /**
     * @brief 双向迭代器; IsConst=true 为 const_iterator, 否则为 iterator。
     * @note iterator 可隐式转换为 const_iterator, 反之不可。
     */
    template<bool IsConst>
    class iterator_t {
        friend class intrusive_rbtree;

        using NodePtrType = std::conditional_t<IsConst, rb_node_base const *, rb_node_base *>;

        NodePtrType Node = nullptr;

        explicit iterator_t(NodePtrType Ptr) noexcept
            : Node(Ptr) {
        }

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept  = std::bidirectional_iterator_tag;
        using value_type        = ValueType;
        using difference_type   = ptrdiff_t;
        using pointer           = std::conditional_t<IsConst, ValueType const *, ValueType *>;
        using reference         = std::conditional_t<IsConst, ValueType const &, ValueType &>;

        /** @brief 默认构造: 产生未关联任何节点的迭代器。 */
        iterator_t() = default;

        /**
         * @brief 从 iterator 到 const_iterator 的隐式转换(反向禁止)。
         * @param Other 源迭代器。
         */
        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        iterator_t(iterator_t<OtherConst> const &Other) noexcept
            : Node(Other.Node) {
        }

        /** @brief 解引用, 返回 ValueType&(const 迭代器返回 ValueType const&)。 */
        reference operator*() const noexcept {
            return *static_cast<pointer>(Node);
        }

        /** @brief 成员访问, 返回 ValueType*(const 迭代器返回 ValueType const*)。 */
        pointer operator->() const noexcept {
            return static_cast<pointer>(Node);
        }

        /** @brief 前置自增: 移动到中序后继。 @return 自身引用。 */
        iterator_t &operator++() noexcept {
            Node = impl::successor(Node);
            return *this;
        }

        /** @brief 后置自增: 返回旧值副本。 */
        iterator_t operator++(i32) noexcept {
            iterator_t Tmp = *this;
            ++(*this);
            return Tmp;
        }

        /** @brief 前置自减: 移动到中序前驱。 @return 自身引用。 */
        iterator_t &operator--() noexcept {
            Node = impl::predecessor(Node);
            return *this;
        }

        /** @brief 后置自减: 返回旧值副本。 */
        iterator_t operator--(i32) noexcept {
            iterator_t Tmp = *this;
            --(*this);
            return Tmp;
        }

        /**
         * @brief 相等比较(支持 iterator 与 const_iterator 互比)。
         * @param Other 右迭代器。
         * @return true 表示指向同一节点。
         */
        template<bool OtherConst>
        bool operator==(iterator_t<OtherConst> const &Other) const noexcept {
            return Node == Other.Node;
        }

        /**
         * @brief 不等比较。
         * @param Other 右迭代器。
         * @return true 表示指向不同节点。
         */
        template<bool OtherConst>
        bool operator!=(iterator_t<OtherConst> const &Other) const noexcept {
            return Node != Other.Node;
        }
    };

    /**
     * @brief 校验全部红黑不变量, O(n), 不抛异常。
     * @return true 表示结构合法。
     * @note 校验 header 哨兵、根黑、根父指针、最小/最大指针、无红红、黑高相等、
     *       父子指针一致、size 与实际节点数一致。
     */
    [[nodiscard]] bool validate() const noexcept {
        if (!impl::isHeader(&Header)) {
            return false;
        }
        rb_node_base const *Root = root();
        if (Root && Root->isRed()) {
            return false;
        }
        if (Root && Root->parent() != &Header) {
            return false;
        }
        if (!Root && (Header.Left != &Header || Header.Right != &Header)) {
            return false;
        }
        if (Root) {
            rb_node_base const *Min = Root;
            while (Min->Left) {
                Min = Min->Left;
            }
            if (Header.Left != Min) {
                return false;
            }
            rb_node_base const *Max = Root;
            while (Max->Right) {
                Max = Max->Right;
            }
            if (Header.Right != Max) {
                return false;
            }
        }
        usize Count = 0;
        bool Valid  = true;
        blackHeight(Root, Count, Valid);
        if constexpr (ConstantTimeSize) {
            return Valid && Count == SizeTracker.Size;
        }
        return Valid;
    }

private:
    /** @brief 将 header 初始化为空树状态。 */
    void initHeader() noexcept {
        Header.reset();
        Header.Left  = &Header;
        Header.Right = &Header;
        SizeTracker.reset();
    }

    /** @brief 返回树根(header 的父指针), 空树为 nullptr。 */
    rb_node_base *root() noexcept {
        return Header.parent();
    }

    /** @brief 返回树根(const 版本)。 */
    rb_node_base const *root() const noexcept {
        return Header.parent();
    }

    /**
     * @brief 从值提取键(委托 KeyOfValue)。
     * @tparam ItemType 待提取键的值的类型。
     * @param Item 待提取键的值。
     * @return 提取出的键(按 KeyOfValue 的返回类型)。
     */
    template<typename ItemType>
    std::invoke_result_t<KeyOfValue const &, ItemType &&> getKeyOf(ItemType &&Item) const {
#if !HAS_EXCEPTIONS
        static_assert(std::is_nothrow_invocable_v<KeyOfValue const &, ItemType &&>,
                      "intrusive_rbtree: KeyOfValue must be nothrow-invocable when exceptions are disabled");
#endif
        return KeyOf(std::forward<ItemType>(Item));
    }

    /**
     * @brief 用比较器比较 Lhs 与 Rhs(异构), 等价于 Compare(Lhs, Rhs)。
     * @tparam Left  左操作数类型。
     * @tparam Right 右操作数类型。
     * @param Lhs 左操作数。
     * @param Rhs 右操作数。
     * @return 左小于右则为 true。
     */
    template<typename Left, typename Right>
    bool isLess(Left const &Lhs, Right const &Rhs) const {
#if !HAS_EXCEPTIONS
        static_assert(std::is_nothrow_invocable_v<CompareFn const &, Left const &, Right const &>,
                      "intrusive_rbtree: comparator must be nothrow-invocable when exceptions are disabled");
#endif
        return Compare(Lhs, Rhs);
    }

    /**
     * @brief 查找节点: 返回匹配节点, 未找到返回 &Header(即 end())。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 匹配节点的 const 指针; 未找到返回 header 指针。
     */
    template<typename KeyType>
    rb_node_base const *findNode(KeyType const &Key) const {
        rb_node_base const *Current = root();
        while (Current) {
            ValueType const &Value = *static_cast<ValueType const *>(Current);
            if (isLess(Key, getKeyOf(Value))) {
                Current = Current->Left;
            }
            else if (isLess(getKeyOf(Value), Key)) {
                Current = Current->Right;
            }
            else {
                return Current;
            }
        }
        return &Header;
    }

    /**
     * @brief 返回第一个「不小于 Key」的节点, 无则返回 &Header。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 下界节点的 const 指针; 无下界返回 header 指针。
     */
    template<typename KeyType>
    rb_node_base const *lowerNode(KeyType const &Key) const {
        rb_node_base const *Current = root();
        rb_node_base const *Result  = &Header;
        while (Current) {
            ValueType const &Value = *static_cast<ValueType const *>(Current);
            if (!isLess(getKeyOf(Value), Key)) // key >= Key
            {
                Result  = Current;
                Current = Current->Left;
            }
            else {
                Current = Current->Right;
            }
        }
        return Result;
    }

    /**
     * @brief 返回第一个「大于 Key」的节点, 无则返回 &Header。
     * @tparam KeyType 待查找的键类型。
     * @param Key 待查找的键。
     * @return 上界节点的 const 指针; 无上界返回 header 指针。
     */
    template<typename KeyType>
    rb_node_base const *upperNode(KeyType const &Key) const {
        rb_node_base const *Current = root();
        rb_node_base const *Result  = &Header;
        while (Current) {
            ValueType const &Value = *static_cast<ValueType const *>(Current);
            if (isLess(Key, getKeyOf(Value))) // Key < key  =>  value > Key
            {
                Result  = Current;
                Current = Current->Left;
            }
            else {
                Current = Current->Right;
            }
        }
        return Result;
    }

    /** @brief 以 Node 为根的子树最小值。 */
    static rb_node_base *minimum(rb_node_base *Node) noexcept {
        while (Node->Left) {
            Node = Node->Left;
        }
        return Node;
    }

    /** @brief 以 Node 为根的子树最大值。 */
    static rb_node_base *maximum(rb_node_base *Node) noexcept {
        while (Node->Right) {
            Node = Node->Right;
        }
        return Node;
    }

    /**
     * @brief 递归校验红黑性质并返回黑高; 违规时置 Valid=false。
     * @param Node  当前子树根。
     * @param Count 累计节点数(用于核对 size)。
     * @param Valid 校验结果(输出)。
     * @return 子树黑高(空节点按 1 计)。
     */
    static ptrdiff_t blackHeight(rb_node_base const *Node, usize &Count, bool &Valid) noexcept {
        if (!Node) {
            return 1;
        }
        ++Count;
        if (Node->Left && Node->Left->parent() != Node) {
            Valid = false;
        }
        if (Node->Right && Node->Right->parent() != Node) {
            Valid = false;
        }

        ptrdiff_t LeftHeight  = blackHeight(Node->Left, Count, Valid);
        ptrdiff_t RightHeight = blackHeight(Node->Right, Count, Valid);
        if (LeftHeight != RightHeight) {
            Valid = false;
        }
        if (Node->isRed() && ((Node->Left && Node->Left->isRed()) || (Node->Right && Node->Right->isRed()))) {
            Valid = false;
        }
        return LeftHeight + (Node->isBlack() ? 1 : 0);
    }

    /** @brief 左旋 Node(要求 Node 有右孩子)。 */
    void rotateLeft(rb_node_base *Node) noexcept {
        rb_node_base *RightChild = Node->Right;
        rb_node_base *Parent     = Node->parent();

        Node->Right = RightChild->Left;
        if (RightChild->Left) {
            RightChild->Left->setParent(Node);
        }

        RightChild->setParent(Parent);
        if (Node == root()) {
            Header.setParent(RightChild);
        }
        else if (Parent->Left == Node) {
            Parent->Left = RightChild;
        }
        else {
            Parent->Right = RightChild;
        }

        RightChild->Left = Node;
        Node->setParent(RightChild);
    }

    /** @brief 右旋 Node(要求 Node 有左孩子)。 */
    void rotateRight(rb_node_base *Node) noexcept {
        rb_node_base *LeftChild = Node->Left;
        rb_node_base *Parent    = Node->parent();

        Node->Left = LeftChild->Right;
        if (LeftChild->Right) {
            LeftChild->Right->setParent(Node);
        }

        LeftChild->setParent(Parent);
        if (Node == root()) {
            Header.setParent(LeftChild);
        }
        else if (Parent->Right == Node) {
            Parent->Right = LeftChild;
        }
        else {
            Parent->Left = LeftChild;
        }

        LeftChild->Right = Node;
        Node->setParent(LeftChild);
    }

    /** @brief 插入后修复红黑性质(CLRS 的 RB-INSERT-FIXUP)。 */
    void insertFixup(rb_node_base *Node) noexcept {
        while (Node != root() && Node->parent()->isRed()) {
            rb_node_base *Parent      = Node->parent();
            rb_node_base *GrandParent = Parent->parent();
            if (Parent == GrandParent->Left) {
                rb_node_base *Uncle = GrandParent->Right;
                if (Uncle && Uncle->isRed()) {
                    Parent->setColor(rb_node_base::Black);
                    Uncle->setColor(rb_node_base::Black);
                    GrandParent->setColor(rb_node_base::Red);
                    Node = GrandParent;
                }
                else {
                    if (Node == Parent->Right) {
                        Node = Parent;
                        rotateLeft(Node);
                        Parent      = Node->parent();
                        GrandParent = Parent->parent();
                    }
                    Parent->setColor(rb_node_base::Black);
                    GrandParent->setColor(rb_node_base::Red);
                    rotateRight(GrandParent);
                    break;
                }
            }
            else {
                rb_node_base *Uncle = GrandParent->Left;
                if (Uncle && Uncle->isRed()) {
                    Parent->setColor(rb_node_base::Black);
                    Uncle->setColor(rb_node_base::Black);
                    GrandParent->setColor(rb_node_base::Red);
                    Node = GrandParent;
                }
                else {
                    if (Node == Parent->Left) {
                        Node = Parent;
                        rotateRight(Node);
                        Parent      = Node->parent();
                        GrandParent = Parent->parent();
                    }
                    Parent->setColor(rb_node_base::Black);
                    GrandParent->setColor(rb_node_base::Red);
                    rotateLeft(GrandParent);
                    break;
                }
            }
        }
        root()->setColor(rb_node_base::Black);
    }

    /**
     * @brief 从树中摘除 Erased 并恢复红黑平衡, 返回 Erased(已摘除的节点)。
     * @param Erased 待摘除节点。
     * @return 被摘除的节点(即 Erased 本身)。
     * @note 采用 CLRS「RB-DELETE」: 后继 relink 而非拷贝, 与 boost::intrusive 一致。
     */
    rb_node_base *eraseNode(rb_node_base *Erased) noexcept {
        rb_node_base *SplicedOut        = Erased;
        rb_node_base *Replacement       = nullptr;
        rb_node_base *ReplacementParent = nullptr;

        if (Erased->Left == nullptr) {
            Replacement = Erased->Right;
        }
        else if (Erased->Right == nullptr) {
            Replacement = Erased->Left;
        }
        else {
            SplicedOut = Erased->Right;
            while (SplicedOut->Left) {
                SplicedOut = SplicedOut->Left;
            }
            Replacement = SplicedOut->Right;
        }

        if (SplicedOut != Erased) {
            // 后继 SplicedOut 顶替 Erased 的位置, Erased 本身被摘除。
            Erased->Left->setParent(SplicedOut);
            SplicedOut->Left = Erased->Left;

            if (SplicedOut != Erased->Right) {
                ReplacementParent = SplicedOut->parent();
                if (Replacement) {
                    Replacement->setParent(ReplacementParent);
                }
                ReplacementParent->Left = Replacement;
                SplicedOut->Right       = Erased->Right;
                Erased->Right->setParent(SplicedOut);
            }
            else {
                ReplacementParent = SplicedOut;
            }

            if (root() == Erased) {
                Header.setParent(SplicedOut);
            }
            else if (Erased->parent()->Left == Erased) {
                Erased->parent()->Left = SplicedOut;
            }
            else {
                Erased->parent()->Right = SplicedOut;
            }
            SplicedOut->setParent(Erased->parent());

            // 后继的原始颜色暂存到已摘除的 Erased 上, 供下方平衡修复判断。
            bool SplicedOutWasBlack = SplicedOut->isBlack();
            SplicedOut->setColor(Erased->isBlack());
            Erased->setColor(SplicedOutWasBlack);
            SplicedOut = Erased;
        }
        else {
            ReplacementParent = Erased->parent();
            if (Replacement) {
                Replacement->setParent(ReplacementParent);
            }
            if (root() == Erased) {
                Header.setParent(Replacement);
            }
            else if (Erased->parent()->Left == Erased) {
                Erased->parent()->Left = Replacement;
            }
            else {
                Erased->parent()->Right = Replacement;
            }

            if (Header.Left == Erased) {
                Header.Left = (Erased->Right == nullptr) ? Erased->parent() : minimum(Replacement);
            }
            if (Header.Right == Erased) {
                Header.Right = (Erased->Left == nullptr) ? Erased->parent() : maximum(Replacement);
            }
        }

        if (SplicedOut->isBlack()) {
            while (Replacement != root() && (Replacement == nullptr || Replacement->isBlack())) {
                if (Replacement == ReplacementParent->Left) {
                    rb_node_base *Sibling = ReplacementParent->Right;
                    if (Sibling->isRed()) {
                        Sibling->setColor(rb_node_base::Black);
                        ReplacementParent->setColor(rb_node_base::Red);
                        rotateLeft(ReplacementParent);
                        Sibling = ReplacementParent->Right;
                    }
                    if ((Sibling->Left == nullptr || Sibling->Left->isBlack()) &&
                        (Sibling->Right == nullptr || Sibling->Right->isBlack())) {
                        Sibling->setColor(rb_node_base::Red);
                        Replacement       = ReplacementParent;
                        ReplacementParent = ReplacementParent->parent();
                    }
                    else {
                        if (Sibling->Right == nullptr || Sibling->Right->isBlack()) {
                            Sibling->Left->setColor(rb_node_base::Black);
                            Sibling->setColor(rb_node_base::Red);
                            rotateRight(Sibling);
                            Sibling = ReplacementParent->Right;
                        }
                        Sibling->setColor(ReplacementParent->isBlack());
                        ReplacementParent->setColor(rb_node_base::Black);
                        if (Sibling->Right) {
                            Sibling->Right->setColor(rb_node_base::Black);
                        }
                        rotateLeft(ReplacementParent);
                        break;
                    }
                }
                else {
                    rb_node_base *Sibling = ReplacementParent->Left;
                    if (Sibling->isRed()) {
                        Sibling->setColor(rb_node_base::Black);
                        ReplacementParent->setColor(rb_node_base::Red);
                        rotateRight(ReplacementParent);
                        Sibling = ReplacementParent->Left;
                    }
                    if ((Sibling->Right == nullptr || Sibling->Right->isBlack()) &&
                        (Sibling->Left == nullptr || Sibling->Left->isBlack())) {
                        Sibling->setColor(rb_node_base::Red);
                        Replacement       = ReplacementParent;
                        ReplacementParent = ReplacementParent->parent();
                    }
                    else {
                        if (Sibling->Left == nullptr || Sibling->Left->isBlack()) {
                            Sibling->Right->setColor(rb_node_base::Black);
                            Sibling->setColor(rb_node_base::Red);
                            rotateLeft(Sibling);
                            Sibling = ReplacementParent->Left;
                        }
                        Sibling->setColor(ReplacementParent->isBlack());
                        ReplacementParent->setColor(rb_node_base::Black);
                        if (Sibling->Left) {
                            Sibling->Left->setColor(rb_node_base::Black);
                        }
                        rotateRight(ReplacementParent);
                        break;
                    }
                }
            }
            if (Replacement) {
                Replacement->setColor(rb_node_base::Black);
            }
        }
        return SplicedOut;
    }

private:
    rb_node_base Header;
    [[no_unique_address]] CompareFn Compare;
    [[no_unique_address]] KeyOfValue KeyOf;
    [[no_unique_address]] impl::size_tracker<ConstantTimeSize> SizeTracker;
};

/**
 * @brief ADL 自由函数 swap。
 * @param L 左树。
 * @param R 右树。
 */
template<typename ValueType, typename CompareFn, typename KeyOfValue, bool ConstantTimeSize>
void swap(intrusive_rbtree<ValueType, CompareFn, KeyOfValue, ConstantTimeSize> &L,
          intrusive_rbtree<ValueType, CompareFn, KeyOfValue, ConstantTimeSize> &R)
    noexcept(std::is_nothrow_swappable_v<CompareFn> && std::is_nothrow_swappable_v<KeyOfValue>) {
    L.swap(R);
}

} // namespace pebble::foundation

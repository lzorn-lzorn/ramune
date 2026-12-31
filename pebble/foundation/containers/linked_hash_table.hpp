//
// Created by Lzorn on 2026/12/29.
//

#ifndef PEBBLE_LINKED_HASH_TABLE_HPP
#define PEBBLE_LINKED_HASH_TABLE_HPP


#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <bit>
#include <unordered_map>
#include <algorithm>

#include <foundation/containers/impl/hash_table_common.hpp>
#include <foundation/common.hpp>
#include <foundation/utilities/ctrl_byte_group.hpp>
#include <foundation/math/common.hpp>


namespace pebble::foundation{

template<
    typename Key,
    typename ValueType,
    typename Hash = std::hash<Key>,
    typename KeyEqual = std::equal_to<Key>,
    typename Allocator = std::allocator<std::pair<const Key, ValueType> > >
class linked_hash_table {
    // 节点 -----------------------------------------------------------------
    // 双向链表的链接指针放在基类子对象中，使末尾哨兵（Sentinel）无需构造
    // `std::pair<const Key, ValueType>`。这使得表可用于键/值类型不可默认构造的情形，
    // 与 std::unordered_map 的要求一致。
    struct node_base {
        node_base *Next = nullptr;
        node_base *Prev = nullptr;
    };

    struct Node : node_base {
        template<typename KTuple, typename TTuple>
        Node(std::piecewise_construct_t, KTuple &&KArgs, TTuple &&TArgs)
            : Value(std::piecewise_construct, std::forward<KTuple>(KArgs), std::forward<TTuple>(TArgs)) {
        }

        std::pair<const Key, ValueType> Value;
    };

    using node_allocator     = typename std::allocator_traits<Allocator>::template rebind_alloc<Node>;
    using node_alloc_traits   = std::allocator_traits<node_allocator>;
    using bucket_allocator   = typename std::allocator_traits<node_allocator>::template rebind_alloc<Node *>;
    using bucket_alloc_traits = std::allocator_traits<bucket_allocator>;
    using group_allocator    = typename std::allocator_traits<node_allocator>::template rebind_alloc<ctrl_byte_group>;
    using group_alloc_traits  = std::allocator_traits<group_allocator>;

    using propagate_on_container_copy_assignment = typename node_alloc_traits::propagate_on_container_copy_assignment;
    using propagate_on_container_move_assignment = typename node_alloc_traits::propagate_on_container_move_assignment;
    using propagate_on_container_swap           = typename node_alloc_traits::propagate_on_container_swap;

    static constexpr size_t GroupSize = ctrl_byte_group::GroupSize; // 16
    using mask_type                    = ctrl_byte_group::mask_type;

public:
    using key_type        = Key;
    using mapped_type     = ValueType;
    using value_type      = std::pair<const Key, ValueType>;
    using size_type       = size_t;
    using difference_type = std::ptrdiff_t;
    using hasher          = Hash;
    using key_equal       = KeyEqual;
    using allocator_type  = Allocator;
    using reference       = value_type &;
    using const_reference = const value_type &;
    using pointer         = typename std::allocator_traits<Allocator>::pointer;
    using const_pointer   = typename std::allocator_traits<Allocator>::const_pointer;

    // 迭代器 --------------------------------------------------------------
    template<bool IsConst>
    class iterator_t {
        friend class linked_hash_table;
        template<bool>
        friend class iterator_t;

        using BasePtr = std::conditional_t<IsConst, const node_base *, node_base *>;
        using NodePtr = std::conditional_t<IsConst, const Node *, Node *>;

        BasePtr Current = nullptr;

        explicit iterator_t(BasePtr InCurrent) noexcept : Current(InCurrent) {
        }

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept  = std::bidirectional_iterator_tag;
        using value_type        = typename linked_hash_table::value_type;
        using difference_type   = typename linked_hash_table::difference_type;
        using pointer           = std::conditional_t<IsConst, const value_type *, value_type *>;
        using reference         = std::conditional_t<IsConst, const value_type &, value_type &>;

        iterator_t() = default;

        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        iterator_t(const iterator_t<OtherConst> &Other) noexcept : Current(Other.Current) {
        }

        reference operator*() const {
            return static_cast<NodePtr>(Current)->Value;
        }

        pointer operator->() const {
            return std::addressof(operator*());
        }

        iterator_t &operator++() noexcept {
            Current = Current->Next;
            return *this;
        }

        iterator_t operator++(i32) noexcept {
            iterator_t Tmp = *this;
            ++*this;
            return Tmp;
        }

        iterator_t &operator--() noexcept {
            Current = Current->Prev;
            return *this;
        }

        iterator_t operator--(i32) noexcept {
            iterator_t Tmp = *this;
            --*this;
            return Tmp;
        }

        // 混合 const/非 const 比较（与 std::unordered_map 互操作）。
        template<bool OtherConst>
        bool operator==(const iterator_t<OtherConst> &Other) const noexcept {
            return Current == Other.Current;
        }

        template<bool OtherConst>
        bool operator!=(const iterator_t<OtherConst> &Other) const noexcept {
            return !(*this == Other);
        }
    };

    using iterator               = iterator_t<false>;
    using const_iterator         = iterator_t<true>;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    // 局部迭代器 --------------------------------------------------------
    // 迭代单个桶（home slot 为 n）的元素。开放寻址会将一个桶的元素分散到
    // 探测序列中，因此这里在全局插入顺序链表上做过滤。它是前向迭代器，与
    // std::unordered_map 对 local_iterator 的要求一致。
    template<bool IsConst>
    class local_iterator_t {
        friend class linked_hash_table;
        template<bool>
        friend class local_iterator_t;

        using OwnerPtr = std::conditional_t<IsConst, const linked_hash_table *, linked_hash_table *>;
        using BasePtr  = std::conditional_t<IsConst, const node_base *, node_base *>;
        using NodePtr  = std::conditional_t<IsConst, const Node *, Node *>;

        OwnerPtr Owner        = nullptr;
        BasePtr Current       = nullptr;
        size_type BucketIndex = 0;

        local_iterator_t(OwnerPtr InOwner, BasePtr InCurrent, size_type InBucket) noexcept
            : Owner(InOwner),
              Current(InCurrent),
              BucketIndex(InBucket) {
        }

        // 前进直到 Current 为哨兵，或指向 home 为 BucketIndex 的节点。
        void advanceToMatch() noexcept {
            while (Current != &Owner->Sentinel && Owner->bucketOfNode(static_cast<const Node *>(Current)) !=
                   BucketIndex) {
                Current = Current->Next;
            }
        }

    public:
        using iterator_category = std::forward_iterator_tag;
        using iterator_concept  = std::forward_iterator_tag;
        using value_type        = typename linked_hash_table::value_type;
        using difference_type   = typename linked_hash_table::difference_type;
        using pointer           = std::conditional_t<IsConst, const value_type *, value_type *>;
        using reference         = std::conditional_t<IsConst, const value_type &, value_type &>;

        local_iterator_t() = default;

        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        local_iterator_t(const local_iterator_t<OtherConst> &Other) noexcept
            : Owner(Other.Owner),
              Current(Other.Current),
              BucketIndex(Other.BucketIndex) {
        }

        reference operator*() const {
            return static_cast<NodePtr>(Current)->Value;
        }

        pointer operator->() const {
            return std::addressof(operator*());
        }

        local_iterator_t &operator++() noexcept {
            Current = Current->Next;
            advanceToMatch();
            return *this;
        }

        local_iterator_t operator++(i32) noexcept {
            local_iterator_t Tmp = *this;
            ++*this;
            return Tmp;
        }

        template<bool OtherConst>
        bool operator==(const local_iterator_t<OtherConst> &Other) const noexcept {
            return Owner == Other.Owner && Current == Other.Current;
        }

        template<bool OtherConst>
        bool operator!=(const local_iterator_t<OtherConst> &Other) const noexcept {
            return !(*this == Other);
        }
    };

    using local_iterator       = local_iterator_t<false>;
    using const_local_iterator = local_iterator_t<true>;

    // 构造 ---------------------------------------------------------
    linked_hash_table()
        : linked_hash_table(0, Hash{}, KeyEqual{}, Allocator{}) {
    }

    explicit linked_hash_table(
        size_type BucketHint,
        const Hash &Hasher     = Hash{},
        const KeyEqual &Equal  = KeyEqual{},
        const Allocator &Alloc = Allocator{})
        : Hasher(Hasher),
          Equal(Equal),
          Alloc(Alloc) {
        Sentinel.Next = &Sentinel;
        Sentinel.Prev = &Sentinel;
        allocateBuckets(BucketHint == 0 ? 16 : BucketHint);
    }

    linked_hash_table(const linked_hash_table &Other)
        : Hasher(Other.Hasher),
          Equal(Other.Equal),
          Alloc(Other.Alloc) {
        Sentinel.Next = &Sentinel;
        Sentinel.Prev = &Sentinel;
        copyFrom(Other);
    }

    linked_hash_table(linked_hash_table &&Other) noexcept(
        std::allocator_traits<Allocator>::is_always_equal::value)
        : Hasher(std::move(Other.Hasher)),
          Equal(std::move(Other.Equal)),
          Alloc(std::move(Other.Alloc)) {
        stealFrom(std::move(Other));
    }

    ~linked_hash_table() {
        clear();
        deallocateBuckets();
    }

    // 拷贝赋值：先拷贝目标分配器构造副本再交换进来。对 always-equal 分配器
    // （std::allocator）给出强异常保证并正确处理分配器传播；对有状态且不传播
    // 的分配器，则用自身分配器逐元素拷贝。
    linked_hash_table &operator=(const linked_hash_table &Other) {
        if (this == &Other) {
            return *this;
        }
        copyAssignImpl(Other);
        return *this;
    }

    linked_hash_table &operator=(linked_hash_table &&Other)
        noexcept(propagate_on_container_move_assignment::value || node_alloc_traits::is_always_equal::value) {
        if (this != &Other) {
            clear();
            deallocateBuckets();
            Hasher = std::move(Other.Hasher);
            Equal  = std::move(Other.Equal);
            if constexpr (propagate_on_container_move_assignment::value) {
                Alloc = std::move(Other.Alloc);
                stealFrom(std::move(Other));
            }
            else if constexpr (node_alloc_traits::is_always_equal::value) {
                stealFrom(std::move(Other));
            }
            else if (Alloc == Other.Alloc) {
                // 分配器相等且不传播: 接管源存储后经"同一"分配器释放, 合法.
                stealFrom(std::move(Other));
            }
            else {
                // 分配器不相等且不传播: 禁止偷取(目标若接管源分配器分配的节点,
                // 释放会交给错误资源). 改为在目标分配器上按元素移动(不可移动时
                // 拷贝)重建, 源表元素经源分配器销毁并释放.
                moveAssignMigrate(std::move(Other));
            }
        }
        return *this;
    }

    // 迭代器 -------------------------------------------------------------
    iterator begin() noexcept {
        return iterator(Sentinel.Next);
    }

    const_iterator begin() const noexcept {
        return const_iterator(Sentinel.Next);
    }

    const_iterator cbegin() const noexcept {
        return begin();
    }

    iterator end() noexcept {
        return iterator(&Sentinel);
    }

    const_iterator end() const noexcept {
        return const_iterator(&Sentinel);
    }

    const_iterator cend() const noexcept {
        return end();
    }

    reverse_iterator rbegin() noexcept {
        return reverse_iterator(end());
    }

    const_reverse_iterator rbegin() const noexcept {
        return const_reverse_iterator(end());
    }

    const_reverse_iterator crbegin() const noexcept {
        return rbegin();
    }

    reverse_iterator rend() noexcept {
        return reverse_iterator(begin());
    }

    const_reverse_iterator rend() const noexcept {
        return const_reverse_iterator(begin());
    }

    const_reverse_iterator crend() const noexcept {
        return rend();
    }

    // ------------------------------------------------------------- 容量
    [[nodiscard]] bool empty() const noexcept {
        return ElementCount == 0;
    }

    [[nodiscard]] size_type size() const noexcept {
        return ElementCount;
    }

    [[nodiscard]] size_type getMaxSize() const noexcept {
        return node_alloc_traits::max_size(node_allocator{Alloc});
    }

    // 修改器 ------------------------------------------------------------
    void clear() noexcept {
        node_base *Curr = Sentinel.Next;
        while (Curr != &Sentinel) {
            node_base *Next = Curr->Next;
            deallocateNode(static_cast<Node *>(Curr));
            Curr = Next;
        }
        Sentinel.Next = &Sentinel;
        Sentinel.Prev = &Sentinel;
        ElementCount  = 0;
        if (Buckets) {
            resetBuckets();
        }
    }

    std::pair<iterator, bool> insert(const value_type &Value) {
        return tryEmplace(Value.first, Value.second);
    }

    std::pair<iterator, bool> insert(value_type &&Value) {
        return tryEmplace(Value.first, std::move(Value.second));
    }

    template<typename P>
        requires std::is_constructible_v<value_type, P &&>
    std::pair<iterator, bool> insert(P &&Value) {
        value_type Tmp(std::forward<P>(Value));
        return tryEmplace(Tmp.first, std::move(Tmp.second));
    }

    template<typename... Args>
    std::pair<iterator, bool> emplace(Args &&... Args_) {
        return insert(value_type(std::forward<Args>(Args_)...));
    }

    template<typename... Args>
    std::pair<iterator, bool> tryEmplace(const key_type &KeyValue, Args &&... Args_) {
        ensureCapacityForInsert();
        return tryEmplaceImpl(KeyValue, std::forward<Args>(Args_)...);
    }

    template<typename... Args>
    std::pair<iterator, bool> tryEmplace(key_type &&KeyValue, Args &&... Args_) {
        ensureCapacityForInsert();
        return tryEmplaceImpl(std::move(KeyValue), std::forward<Args>(Args_)...);
    }

    template<typename M>
    std::pair<iterator, bool> insertOrAssign(const key_type &KeyValue, M &&Obj) {
        if (iterator It = find(KeyValue); It != end()) {
            It->second = std::forward<M>(Obj);
            return {It, false};
        }
        return {tryEmplace(KeyValue, std::forward<M>(Obj)).first, true};
    }

    template<typename M>
    std::pair<iterator, bool> insertOrAssign(key_type &&KeyValue, M &&Obj) {
        if (iterator It = find(KeyValue); It != end()) {
            It->second = std::forward<M>(Obj);
            return {It, false};
        }
        return {tryEmplace(std::move(KeyValue), std::forward<M>(Obj)).first, true};
    }

    iterator erase(const_iterator Pos) {
        if (Pos == cend()) [[unlikely]] {
            return end();
        }
        Node *Target = static_cast<Node *>(const_cast<node_base *>(Pos.Current));
        iterator Next(Target->Next);
        eraseNode(Target);
        return Next;
    }

    size_type erase(const key_type &KeyValue) {
        Node *Found = findNode(KeyValue);
        if (!Found) [[unlikely]] {
            return 0;
        }
        eraseNode(Found);
        return 1;
    }

    iterator erase(const_iterator First, const_iterator Last) {
        while (First != Last) {
            First = erase(First);
        }
        return iterator(const_cast<node_base *>(Last.Current));
    }

    void swap(linked_hash_table &Other) noexcept(
        std::allocator_traits<Allocator>::is_always_equal::value) {
        using std::swap;
        swap(Hasher, Other.Hasher);
        swap(Equal, Other.Equal);
        if constexpr (propagate_on_container_swap::value) {
            swap(Alloc, Other.Alloc);
        }
        swap(Buckets, Other.Buckets);
        swap(Groups, Other.Groups);
        swap(BucketCount, Other.BucketCount);
        swap(ElementCount, Other.ElementCount);
        swap(GrowthThreshold, Other.GrowthThreshold);
        swap(MaxLoadFactor, Other.MaxLoadFactor);
        relinkAfterSwap(Other);
    }

    // 查找 ---------------------------------------------------------------
    iterator find(const key_type &KeyValue) {
        Node *Found = findNode(KeyValue);
        return Found ? iterator(Found) : end();
    }

    const_iterator find(const key_type &KeyValue) const {
        const Node *Found = findNode(KeyValue);
        return Found ? const_iterator(Found) : cend();
    }

    [[nodiscard]] bool contains(const key_type &KeyValue) const {
        return findNode(KeyValue) != nullptr;
    }

    mapped_type &at(const key_type &KeyValue) {
        if (mapped_type *P = tryAt(KeyValue)) [[likely]]
            return *P;
        raise<std::out_of_range>("linked_hash_table::at: key not found (size {})", ElementCount);
    }

    const mapped_type &at(const key_type &KeyValue) const {
        if (const mapped_type *P = tryAt(KeyValue)) [[likely]]
            return *P;
        raise<std::out_of_range>("linked_hash_table::at: key not found (size {})", ElementCount);
    }

    mapped_type &operator[](const key_type &KeyValue) {
        return tryEmplace(KeyValue).first->second;
    }

    mapped_type &operator[](key_type &&KeyValue) {
        return tryEmplace(std::move(KeyValue)).first->second;
    }

private:
    mapped_type *tryAt(const key_type &KeyValue) {
        Node *Found = findNode(KeyValue);
        return Found ? &Found->Value.second : nullptr;
    }

    const mapped_type *tryAt(const key_type &KeyValue) const {
        const Node *Found = findNode(KeyValue);
        return Found ? &Found->Value.second : nullptr;
    }
public:
    // 哈希策略 ----------------------------------------------------------
    [[nodiscard]] float getLoadFactor() const noexcept {
        return BucketCount
                   ? static_cast<float>(ElementCount) / static_cast<float>(BucketCount)
                   : 0.f;
    }

    [[nodiscard]] float getMaxLoadFactor() const noexcept {
        return MaxLoadFactor;
    }

    void setMaxLoadFactor(float ML) {
        if (!(ML > 0.f && ML <= 1.f)) [[unlikely]] {
            raise<std::out_of_range>("linked_hash_table::setMaxLoadFactor: {} not in (0, 1]", ML);
        }
        MaxLoadFactor = ML;
        updateGrowthThreshold();
    }

    void rehash(size_type Count) {
        Count = (std::max)(Count, static_cast<size_type>(static_cast<double>(ElementCount) / MaxLoadFactor) + 1);
        const size_type Target = roundUpToPowerOfTwo<16>(Count);
        if (Target > BucketCount) {
            rehashImpl(Target);
        }
    }

    void reserve(size_type Count) {
        rehash(static_cast<size_type>(static_cast<double>(Count) / MaxLoadFactor) + 1);
    }

    [[nodiscard]] size_type getBucketCount() const noexcept {
        return BucketCount;
    }

    [[nodiscard]] size_type getMaxBucketCount() const noexcept {
        return size_type{1} << (std::numeric_limits<size_type>::digits - 1);
    }

    [[nodiscard]] size_type getBucket(const key_type &KeyValue) const {
        return hashKey(KeyValue) & (BucketCount - 1);
    }

    [[nodiscard]] size_type getBucketSize(size_type N) const {
        size_type Count = 0;
        for (const node_base *C = Sentinel.Next; C != &Sentinel; C = C->Next) {
            if (bucketOfNode(static_cast<const Node *>(C)) == N) {
                ++Count;
            }
        }
        return Count;
    }

    local_iterator begin(size_type N) noexcept {
        local_iterator It(this, Sentinel.Next, N);
        It.advanceToMatch();
        return It;
    }

    const_local_iterator begin(size_type N) const noexcept {
        const_local_iterator It(this, Sentinel.Next, N);
        It.advanceToMatch();
        return It;
    }

    const_local_iterator cbegin(size_type N) const noexcept {
        return begin(N);
    }

    local_iterator end(size_type N) noexcept {
        return local_iterator(this, &Sentinel, N);
    }

    const_local_iterator end(size_type N) const noexcept {
        return const_local_iterator(this, &Sentinel, N);
    }

    const_local_iterator cend(size_type N) const noexcept {
        return end(N);
    }

    [[nodiscard]] hasher getHasher() const {
        return Hasher;
    }

    [[nodiscard]] key_equal getKeyEqual() const {
        return Equal;
    }

    [[nodiscard]] allocator_type getAllocator() const noexcept {
        return Alloc;
    }

private:
    // --------------------------------------------------------------- 哈希
    // 终结器/指纹/掩码/2 的幂取整/分组运算等共享工具统一在
    // <foundation/containers/impl/HashTableDetail.hpp>（impl）。

    [[nodiscard]] size_type hashKey(const key_type &KeyValue) const {
        return impl::mixHash(Hasher(KeyValue));
    }

    // 存活节点的 home slot（供 getBucketSize / 桶迭代器使用）。
    [[nodiscard]] size_type bucketOfNode(const Node *N) const {
        return hashKey(N->Value.first) & (BucketCount - 1);
    }

    // ------------------------------------------------------------ 分配
    void allocateBuckets(size_type Count) noexcept(!GHasExceptionsFeature) {
        BucketCount                = roundUpToPowerOfTwo(Count);
        const size_type GroupCount = BucketCount / GroupSize;

        bucket_allocator BucketAlloc{Alloc};
        group_allocator GroupAlloc{Alloc};

        Node** NewBuckets          = nullptr;
        ctrl_byte_group* NewGroups = nullptr;

#if HAS_EXCEPTIONS
        try {
            NewBuckets = bucket_alloc_traits::allocate(BucketAlloc, BucketCount);
            std::fill_n(NewBuckets, BucketCount, static_cast<Node *>(nullptr));
            NewGroups = group_alloc_traits::allocate(GroupAlloc, GroupCount);
            for (size_type I = 0; I < GroupCount; ++I) {
                group_alloc_traits::construct(GroupAlloc, NewGroups + I); // 默认构造 => 空
            }
        }
        catch (...) {
            if (NewGroups) {
                group_alloc_traits::deallocate(GroupAlloc, NewGroups, GroupCount);
            }

            bucket_alloc_traits::deallocate(BucketAlloc, NewBuckets, BucketCount);
            throw;
        }
#else
        // 无异常模式: 分配走 tryAllocate(失败返回 nullptr), 失败即终止 —— 构造阶段
        // 没有可恢复路径, 池不成立即 abort 是唯一安全选择。
        static_assert(std::is_nothrow_default_constructible_v<ctrl_byte_group>);

        NewBuckets = tryAllocate(BucketAlloc, BucketCount);
        if (!NewBuckets) {
            raise<std::bad_alloc>("linked_hash_table::allocateBuckets: bucket allocation failed (count {})", BucketCount);
        }

        std::fill_n(NewBuckets, BucketCount, static_cast<Node *>(nullptr));

        NewGroups = tryAllocate(GroupAlloc, GroupCount);
        if (!NewGroups) {
            bucket_alloc_traits::deallocate(BucketAlloc, NewBuckets, BucketCount);
            raise<std::bad_alloc>("linked_hash_table::allocateBuckets: group allocation failed (count {})", GroupCount);
        }
        for (size_type I = 0; I < GroupCount; ++I) {
            group_alloc_traits::construct(GroupAlloc, NewGroups + I);
        }
#endif
        Buckets = NewBuckets;
        Groups  = NewGroups;
        updateGrowthThreshold();
    }

    void deallocateBuckets() noexcept {
        if (Buckets) {
            bucket_allocator BucketAlloc{Alloc};
            bucket_alloc_traits::deallocate(BucketAlloc, Buckets, BucketCount);
            Buckets = nullptr;
        }
        if (Groups) {
            group_allocator GroupAlloc{Alloc};
            const size_type GroupCount = BucketCount / GroupSize;
            for (size_type I = 0; I < GroupCount; ++I) {
                group_alloc_traits::destroy(GroupAlloc, Groups + I);
            }
            group_alloc_traits::deallocate(GroupAlloc, Groups, GroupCount);
            Groups = nullptr;
        }
    }

    void resetBuckets() noexcept {
        std::fill_n(Buckets, BucketCount, static_cast<Node *>(nullptr));
        for (size_type I = 0; I < BucketCount / GroupSize; ++I) {
            Groups[I] = ctrl_byte_group{};
        }
    }

    void updateGrowthThreshold() noexcept {
        GrowthThreshold = static_cast<size_type>(static_cast<double>(BucketCount) * MaxLoadFactor);
        // 始终至少保留一个空槽，以保证探测能终止。
        if (GrowthThreshold >= BucketCount) {
            GrowthThreshold = BucketCount - 1;
        }
    }

    // -------------------------------------------------------------- 查找/插入
    Node *findNode(const key_type &KeyValue) const {
        // 移动后（BucketCount == 0）表为合法空状态：所有查询都应等价于空表。
        if (BucketCount == 0) [[unlikely]] {
            return nullptr;
        }
        const size_type H          = hashKey(KeyValue);
        const auto FP              = impl::getFingerprintOf(H);
        const size_type Mask       = BucketCount - 1;
        const size_type GroupCount = BucketCount / GroupSize;
        size_type Group            = (H & Mask) / GroupSize;
        size_t Start               = (H & Mask) % GroupSize;

        for (size_type Probe = 0; Probe <= GroupCount; ++Probe) {
            const ctrl_byte_group &G = Groups[Group];
            const mask_type Tail      = impl::getTailMask(Start);

            mask_type Match = G.matchFingerprint(FP) & Tail;
            while (Match) {
                const auto Bit       = static_cast<size_t>(std::countr_zero(Match));
                const size_type Slot = Group * GroupSize + Bit;
                Node *Candidate      = Buckets[Slot];
                if (Candidate && Equal(Candidate->Value.first, KeyValue)) [[likely]] {
                    return Candidate;
                }
                Match &= static_cast<mask_type>(Match - 1);
            }

            if (G.matchEmpty() & Tail) [[unlikely]] {
                break;
            }

            Group = (Group + 1) & (GroupCount - 1);
            Start = 0;
        }
        return nullptr;
    }

    template<typename K, typename... Args>
    std::pair<iterator, bool> tryEmplaceImpl(K &&KeyValue, Args &&... Args_) noexcept (!GHasExceptionsFeature){
        const size_type H          = hashKey(KeyValue);
        const auto FP      = impl::getFingerprintOf(H);
        const size_type Mask       = BucketCount - 1;
        const size_type GroupCount = BucketCount / GroupSize;
        size_type Group            = (H & Mask) / GroupSize;
        size_t Start               = (H & Mask) % GroupSize;

        for (size_type Probe = 0; Probe <= GroupCount; ++Probe) {
            ctrl_byte_group &G  = Groups[Group];
            const mask_type Tail = impl::getTailMask(Start);

            mask_type Match = G.matchFingerprint(FP) & Tail;
            while (Match) {
                const auto Bit       = static_cast<size_t>(std::countr_zero(Match));
                const size_type Slot = Group * GroupSize + Bit;
                Node *Candidate      = Buckets[Slot];
                if (Candidate && Equal(Candidate->Value.first, KeyValue)) {
                    return {iterator{Candidate}, false};
                }
                Match &= static_cast<mask_type>(Match - 1);
            }

            if (const mask_type EmptyMask = G.matchEmpty() & Tail) {
                const auto Bit       = static_cast<size_t>(std::countr_zero(EmptyMask));
                const size_type Slot = Group * GroupSize + Bit;
                Node *NewNode        = allocateNode(std::forward<K>(KeyValue), std::forward<Args>(Args_)...);
                Buckets[Slot]        = NewNode;
                G.set(Bit, FP);
                linkTail(NewNode);
                ++ElementCount;
                return {iterator{NewNode}, true};
            }

            Group = (Group + 1) & (GroupCount - 1);
            Start = 0;
        }
        raise<std::overflow_error>("linked_hash_table::tryEmplace: no empty slot (buckets {}, size {})",
                                   BucketCount, ElementCount);
    }

    // --------------------------------------------------------------- 删除
    // 向后移位删除：无需墓碑即可保持探测簇连续。对每个后继元素重新计算其
    // home；仅当其在循环探测序上位于空洞处或之前时，才将其移入空洞。
    void eraseFromBuckets(Node *Target) {
        const size_type Mask = BucketCount - 1;
        const size_type H    = hashKey(Target->Value.first);
        size_type Slot       = H & Mask;
        while (Buckets[Slot] != Target) {
            Slot = (Slot + 1) & Mask;
        }

        size_type I = Slot;
        size_type J = (Slot + 1) & Mask;
        while (Buckets[J] != nullptr) {
            const size_type JH   = hashKey(Buckets[J]->Value.first);
            const size_type Home = JH & Mask;
            if (((I - Home) & Mask) < ((J - Home) & Mask)) {
                Buckets[I] = Buckets[J];
                Groups[impl::getGroupIndexOf(I)].set(impl::getSlotInGroup(I), impl::getFingerprintOf(JH));
                I = J;
            }
            J = (J + 1) & Mask;
        }
        Buckets[I] = nullptr;
        Groups[impl::getGroupIndexOf(I)].set(impl::getSlotInGroup(I), ctrl_byte_group::EmptyByte);
    }

    void eraseNode(Node *Target) {
        eraseFromBuckets(Target);
        unlink(Target);
        deallocateNode(Target);
        --ElementCount;
    }

    // ---------------------------------------------------------------- 重哈希
    void rehashImpl(size_type NewBucketCount) noexcept(!GHasExceptionsFeature) {
        NewBucketCount                = roundUpToPowerOfTwo(NewBucketCount);
        const size_type NewGroupCount = NewBucketCount / GroupSize;

        bucket_allocator BucketAlloc{Alloc};
        group_allocator GroupAlloc{Alloc};

        Node **NewBuckets           = nullptr;
        ctrl_byte_group* NewGroups  = nullptr;

#if HAS_EXCEPTIONS
        try {
            NewBuckets = bucket_alloc_traits::allocate(BucketAlloc, NewBucketCount);
            std::fill_n(NewBuckets, NewBucketCount, static_cast<Node *>(nullptr));
            NewGroups = group_alloc_traits::allocate(GroupAlloc, NewGroupCount);
            for (size_type I = 0; I < NewGroupCount; ++I) {
                group_alloc_traits::construct(GroupAlloc, NewGroups + I);
            }
        }
        catch (...) {
            if (NewGroups) {
                group_alloc_traits::deallocate(GroupAlloc, NewGroups, NewGroupCount);
            }
            bucket_alloc_traits::deallocate(BucketAlloc, NewBuckets, NewBucketCount);
            throw;
        }

        try {
            const size_type NewMask = NewBucketCount - 1;
            node_base *Curr          = Sentinel.Next;
            while (Curr != &Sentinel) {
                Node *N           = static_cast<Node *>(Curr);
                const size_type H = hashKey(N->Value.first);
                size_type Slot    = H & NewMask;
                while (NewBuckets[Slot] != nullptr) {
                    Slot = (Slot + 1) & NewMask;
                }
                NewBuckets[Slot] = N;
                NewGroups[Slot / GroupSize].set(Slot % GroupSize, impl::getFingerprintOf(H));
                Curr = Curr->Next;
            }
        }
        catch (...) {
            for (size_type I = 0; I < NewGroupCount; ++I) {
                group_alloc_traits::destroy(GroupAlloc, NewGroups + I);
            }
            group_alloc_traits::deallocate(GroupAlloc, NewGroups, NewGroupCount);
            bucket_alloc_traits::deallocate(BucketAlloc, NewBuckets, NewBucketCount);
            throw;
        }
#else
        // 无异常模式：所有可能失败的依赖必须在编译期  nothrow
        static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                      "rehash requires noexcept hashKey when exceptions are disabled");
        static_assert(std::is_nothrow_default_constructible_v<ctrl_byte_group>);

        size_type ConstructedGroups = 0;

        NewBuckets = tryAllocate(BucketAlloc, NewBucketCount);
        if (!NewBuckets) {
            raise<std::bad_alloc>("linked_hash_table::rehash: bucket allocation failed (count {})", NewBucketCount);
        }
        std::fill_n(NewBuckets, NewBucketCount, static_cast<Node *>(nullptr));

        NewGroups = tryAllocate(GroupAlloc, NewGroupCount);
        if (!NewGroups) {
            bucket_alloc_traits::deallocate(BucketAlloc, NewBuckets, NewBucketCount);
            raise<std::bad_alloc>("linked_hash_table::rehash: group allocation failed (count {})", NewGroupCount);
        }
        for (; ConstructedGroups < NewGroupCount; ++ConstructedGroups) {
            group_alloc_traits::construct(GroupAlloc, NewGroups + ConstructedGroups);
        }

        const size_type NewMask = NewBucketCount - 1;
        node_base *Curr          = Sentinel.Next;
        while (Curr != &Sentinel) {
            Node *N           = static_cast<Node *>(Curr);
            const size_type H = hashKey(N->Value.first);   // static_assert 已保证 nothrow
            size_type Slot    = H & NewMask;
            while (NewBuckets[Slot] != nullptr) {
                Slot = (Slot + 1) & NewMask;
            }
            NewBuckets[Slot] = N;
            NewGroups[Slot / GroupSize].set(Slot % GroupSize, impl::getFingerprintOf(H));
            Curr = Curr->Next;
        }
#endif

        Node **OldBuckets             = Buckets;
        ctrl_byte_group *OldGroups    = Groups;
        const size_type OldCount      = BucketCount;
        const size_type OldGroupCount = OldCount / GroupSize;

        Buckets     = NewBuckets;
        Groups      = NewGroups;
        BucketCount = NewBucketCount;
        updateGrowthThreshold();

        for (size_type I = 0; I < OldGroupCount; ++I) {
            group_alloc_traits::destroy(GroupAlloc, OldGroups + I);
        }
        group_alloc_traits::deallocate(GroupAlloc, OldGroups, OldGroupCount);
        bucket_alloc_traits::deallocate(BucketAlloc, OldBuckets, OldCount);
    }

    void ensureCapacityForInsert() {
        if (ElementCount + 1 > GrowthThreshold) [[unlikely]] {
            rehashImpl(BucketCount >= (std::numeric_limits<size_type>::max() >> 1)
                           ? BucketCount
                           : BucketCount * 2);
        }
    }

    // ------------------------------------------------------------ 节点分配
    template<typename K, typename... Args>
    Node *allocateNode(K &&KeyValue, Args &&... Args_) {
        node_allocator NodeAlloc{Alloc};
        Node *P = tryAllocate(NodeAlloc, 1);
        if (!P) [[unlikely]] {
            raise<std::bad_alloc>("linked_hash_table::allocateNode: node allocation failed");
        }
        // 节点构造失败时归还内存, 异常继续传播.
        auto deallocOnFailure = scope_fail([&] {
            node_alloc_traits::deallocate(NodeAlloc, P, 1);
        });
        node_alloc_traits::construct(
                                       NodeAlloc,
                                       P,
                                       std::piecewise_construct,
                                       std::forward_as_tuple(std::forward<K>(KeyValue)),
                                       std::forward_as_tuple(std::forward<Args>(Args_)...));
        return P;
    }

    void deallocateNode(Node *P) noexcept {
        node_allocator NodeAlloc{Alloc};
        node_alloc_traits::destroy(NodeAlloc, P);
        node_alloc_traits::deallocate(NodeAlloc, P, 1);
    }

    // 分配器传播策略（经 if constexpr 编译期分派） ------------------
    void copyAssignImpl(const linked_hash_table &Other) {
        if constexpr (propagate_on_container_copy_assignment::value || node_alloc_traits::is_always_equal::value) {
            // 分配器传播或恒等：直接拷贝构造再交换（强异常保证）。
            linked_hash_table Tmp(Other);
            swap(Tmp);
        }
        else {
            // 保留自身分配器；把 Other 的策略与元素拷贝进临时对象。
            linked_hash_table Tmp(0, Other.Hasher, Other.Equal, Alloc);
            Tmp.copyFrom(Other);
            swap(Tmp);
        }
    }

    // 链表操作 --------------------------------------------------------
    void linkTail(node_base *Target) noexcept {
        Target->Prev        = Sentinel.Prev;
        Target->Next        = &Sentinel;
        Sentinel.Prev->Next = Target;
        Sentinel.Prev       = Target;
    }

    void unlink(node_base *Target) noexcept {
        Target->Prev->Next = Target->Next;
        Target->Next->Prev = Target->Prev;
        Target->Next       = nullptr;
        Target->Prev       = nullptr;
    }

    // 所有权 -------------------------------------------------------------
    void copyFrom(const linked_hash_table &Other) {
#if !HAS_EXCEPTIONS
        static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                      "copyFrom requires noexcept hashKey when exceptions are disabled");
#endif
        allocateBuckets(Other.BucketCount == 0 ? 16 : Other.BucketCount);
        
        auto Rollback = scope_fail([this] {
            clear();
            deallocateBuckets();
        });
        const node_base *Curr = Other.Sentinel.Next;
        while (Curr != &Other.Sentinel) {
            const Node *Src   = static_cast<const Node *>(Curr);
            const size_type H = hashKey(Src->Value.first);
            Node *NewNode     = allocateNode(Src->Value.first, Src->Value.second);
            size_type Slot    = H & (BucketCount - 1);
            while (Buckets[Slot] != nullptr) {
                Slot = (Slot + 1) & (BucketCount - 1);
            }
            Buckets[Slot] = NewNode;
            Groups[impl::getGroupIndexOf(Slot)].set(impl::getSlotInGroup(Slot), impl::getFingerprintOf(H));
            linkTail(NewNode);
            ++ElementCount;
            Curr = Curr->Next;
        }
    }

    void stealFrom(linked_hash_table &&Other) noexcept {
        Buckets         = Other.Buckets;
        Groups          = Other.Groups;
        BucketCount     = Other.BucketCount;
        ElementCount    = Other.ElementCount;
        GrowthThreshold = Other.GrowthThreshold;
        MaxLoadFactor   = Other.MaxLoadFactor;

        if (Other.ElementCount == 0) {
            Sentinel.Next = &Sentinel;
            Sentinel.Prev = &Sentinel;
        }
        else {
            Sentinel.Next       = Other.Sentinel.Next;
            Sentinel.Prev       = Other.Sentinel.Prev;
            Sentinel.Next->Prev = &Sentinel;
            Sentinel.Prev->Next = &Sentinel;
        }

        Other.Buckets         = nullptr;
        Other.Groups          = nullptr;
        Other.BucketCount     = 0;
        Other.ElementCount    = 0;
        Other.GrowthThreshold = 0;
        Other.Sentinel.Next   = &Other.Sentinel;
        Other.Sentinel.Prev   = &Other.Sentinel;
    }

    // 移动赋值 · 分配器不相等且不传播: 在目标分配器上重建桶并按元素移动
    // (不可移动时拷贝)重建节点; 失败回滚目标表(源表不受影响); 成功后经源
    // 分配器销毁源节点并释放源存储 —— 与标准容器 POCMA=false 语义一致.
    void moveAssignMigrate(linked_hash_table &&Other) {
        allocateBuckets(Other.BucketCount == 0 ? 16 : Other.BucketCount);
        // 失败回滚: 销毁已构造节点并释放桶/组存储(源表不受影响), 异常继续传播.
        auto Rollback = scope_fail([this] {
            clear();
            deallocateBuckets();
        });
        node_base *Curr = Other.Sentinel.Next;
        while (Curr != &Other.Sentinel) {
            Node *Src          = static_cast<Node *>(Curr);
            const size_type H  = hashKey(Src->Value.first);
            Node *NewNode      = allocateNode(Src->Value.first,
                                              std::move_if_noexcept(Src->Value.second));
            size_type Slot     = H & (BucketCount - 1);
            while (Buckets[Slot] != nullptr) {
                Slot = (Slot + 1) & (BucketCount - 1);
            }
            Buckets[Slot] = NewNode;
            Groups[impl::getGroupIndexOf(Slot)].set(impl::getSlotInGroup(Slot), impl::getFingerprintOf(H));
            linkTail(NewNode);
            ++ElementCount;
            Curr = Curr->Next;
        }
        Other.clear();            // 经源分配器销毁全部节点
        Other.deallocateBuckets(); // 经源分配器释放桶/组存储
    }

    // `swap` 交换了数组指针与计数器，但每个对象的 Sentinel 是固定子对象，
    // 因此链表必须重新链接到各自新的所有者。
    void relinkAfterSwap(linked_hash_table &Other) noexcept {
        node_base *const AHead = Sentinel.Next;
        node_base *const ATail = Sentinel.Prev;
        node_base *const BHead = Other.Sentinel.Next;
        node_base *const BTail = Other.Sentinel.Prev;

        if (BHead == &Other.Sentinel) {
            Sentinel.Next = &Sentinel;
            Sentinel.Prev = &Sentinel;
        }
        else {
            Sentinel.Next = BHead;
            Sentinel.Prev = BTail;
            BHead->Prev   = &Sentinel;
            BTail->Next   = &Sentinel;
        }

        if (AHead == &Sentinel) {
            Other.Sentinel.Next = &Other.Sentinel;
            Other.Sentinel.Prev = &Other.Sentinel;
        }
        else {
            Other.Sentinel.Next = AHead;
            Other.Sentinel.Prev = ATail;
            AHead->Prev         = &Other.Sentinel;
            ATail->Next         = &Other.Sentinel;
        }
    }

private:
    Hash Hasher;
    KeyEqual Equal;
    Allocator Alloc;

    node_base Sentinel; // 末尾哨兵；仅携带链接指针，无值
    Node **Buckets            = nullptr;
    ctrl_byte_group *Groups   = nullptr;
    size_type BucketCount     = 0;
    size_type ElementCount    = 0;
    size_type GrowthThreshold = 0;
    float MaxLoadFactor       = 0.875f;
};

template<typename Key, typename ValueType, typename Hash, typename KeyEqual, typename Allocator>
void swap(linked_hash_table<Key, ValueType, Hash, KeyEqual, Allocator> &L,
          linked_hash_table<Key, ValueType, Hash, KeyEqual, Allocator> &R) noexcept(noexcept(L.swap(R))) {
    L.swap(R);
}

} // namespace pebble::foundation

#endif //PEBBLE_LINKED_HASH_TABLE_HPP

#ifndef PEBBLE_FLAT_HASH_TABLE_HPP
#define PEBBLE_FLAT_HASH_TABLE_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <bit>
#include <algorithm>

#include <foundation/utilities/ctrl_byte_group.hpp>
#include <foundation/containers/impl/hash_table_common.hpp>
#include <foundation/math/common.hpp>

namespace pebble::foundation{
template<
    typename Key,
    typename ValueType,
    typename Hash = std::hash<Key>,
    typename KeyEqual = std::equal_to<Key>,
    typename Allocator = std::allocator<std::pair<const Key, ValueType> > >
class flat_hash_table {
public:
    using value_type      = std::pair<const Key, ValueType>;
    using key_type        = Key;
    using mapped_type     = ValueType;
    using size_type       = usize;
    using difference_type = std::ptrdiff_t;
    using hasher          = Hash;
    using key_equal       = KeyEqual;
    using allocator_type  = Allocator;
    using reference       = value_type &;
    using const_reference = const value_type &;
    using pointer         = typename std::allocator_traits<Allocator>::pointer;
    using const_pointer   = typename std::allocator_traits<Allocator>::const_pointer;

private:
    using slot_allocator     = typename std::allocator_traits<Allocator>::template rebind_alloc<value_type>;
    using slot_alloc_traits  = std::allocator_traits<slot_allocator>;
    using group_allocator    = typename std::allocator_traits<slot_allocator>::template rebind_alloc<ctrl_byte_group>;
    using group_alloc_traits = std::allocator_traits<group_allocator>;

    using propagate_on_container_copy_assignment = typename slot_alloc_traits::propagate_on_container_copy_assignment;
    using propagate_on_container_move_assignment = typename slot_alloc_traits::propagate_on_container_move_assignment;
    using propagate_on_container_swap            = typename slot_alloc_traits::propagate_on_container_swap;

    static constexpr usize GroupSize = 16;
    using mask_type                  = ctrl_byte_group::mask_type;

    template<bool IsConst>
    class iterator_t {
        friend class flat_hash_table;
        template<bool>
        friend class iterator_t;

        using owner_pointer = std::conditional_t<IsConst, flat_hash_table const *, flat_hash_table *>;
        using slot_pointer  = std::conditional_t<IsConst, value_type const *, value_type *>;

        owner_pointer Owner   = {nullptr};
        slot_pointer  Current = {nullptr};

        explicit iterator_t(owner_pointer Owner, slot_pointer Current)
            : Owner{Owner}
          , Current{Current} {
        }

        // @brief 向前移动的时候跳过空槽
        void skipEmptyForward() noexcept {
            if (!Owner->Slots) [[unlikely]] {
                return;
            }
            slot_pointer const End = Owner->Slots + Owner->BucketCount;
            while (Current != End && !Owner->isOccupiedSlot(static_cast<size_type>(Current - Owner->Slots))) {
                ++Current;
            }
        }

        // @brief 向后移动的时候跳过空槽
        void skipEmptyBackward() noexcept {
            if (!Owner->Slots) [[unlikely]] {
                return;
            }
            while (Current != Owner->Slots && !Owner->isOccupiedSlot(static_cast<size_type>(Current - Owner->Slots))) {
                --Current;
            }
        }

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept  = std::bidirectional_iterator_tag;
        using value_type        = typename flat_hash_table::value_type;
        using difference_type   = typename flat_hash_table::difference_type;
        using pointer           = std::conditional_t<IsConst, value_type const *, value_type *>;
        using reference         = std::conditional_t<IsConst, value_type const &, value_type &>;

        iterator_t() = default;

        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        iterator_t(iterator_t<OtherConst> const &Other) noexcept
            : Owner{Other}
          , Current{Other.Current} {
        }

        reference operator*() const {
            return *Current;
        }

        pointer operator->() const {
            return std::addressof(operator*());
        }

        iterator_t &operator++() noexcept {
            ++Current;
            skipEmptyForward();
            return *this;
        }

        iterator_t operator++(i32) noexcept {
            iterator_t Tmp = *this;
            ++*this;
            return Tmp;
        }

        iterator_t &operator--() noexcept {
            --Current;
            skipEmptyBackward();
            return *this;
        }

        iterator_t operator--(i32) noexcept {
            iterator_t Tmp = *this;
            --*this;
            return Tmp;
        }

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

    template<bool IsConst>
    class local_iterator_t {
        friend class flat_hash_table;
        template<bool>
        friend class local_iterator_t;

        using owner_pointer = std::conditional_t<IsConst, flat_hash_table const *, flat_hash_table *>;
        using slot_pointer  = std::conditional_t<IsConst, value_type const *, value_type *>;

        owner_pointer Owner       = nullptr;
        slot_pointer  Current     = nullptr;
        size_type     BucketIndex = 0;

        explicit local_iterator_t(owner_pointer InOwner, slot_pointer InCurrent, size_type InBucket) noexcept
            : Owner(InOwner)
          , Current(InCurrent)
          , BucketIndex(InBucket) {
        }

        void advanceToMatch() noexcept {
            if (!Owner->Slots) [[unlikely]] {
                return;
            }
            const slot_pointer End = Owner->Slots + Owner->BucketCount;
            while (Current != End) {
                if (const auto I = static_cast<size_type>(Current - Owner->Slots); Owner->isOccupiedSlot(I) && Owner->homeOfSlot(I) == BucketIndex) {
                    return;
                }
                ++Current;
            }
        }

    public:
        using iterator_category = std::forward_iterator_tag;
        using iterator_concept  = std::forward_iterator_tag;
        using value_type        = typename flat_hash_table::value_type;
        using difference_type   = typename flat_hash_table::difference_type;
        using pointer           = std::conditional_t<IsConst, const value_type *, value_type *>;
        using reference         = std::conditional_t<IsConst, const value_type &, value_type &>;

        local_iterator_t() = default;

        template<bool OtherConst>
            requires (IsConst && !OtherConst)
        local_iterator_t(const local_iterator_t<OtherConst> &Other) noexcept
            : Owner(Other.Owner)
          , Current(Other.Current)
          , BucketIndex(Other.BucketIndex) {
        }

        reference operator*() const {
            return *Current;
        }

        pointer operator->() const {
            return std::addressof(operator*());
        }

        local_iterator_t &operator++() noexcept {
            ++Current;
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

    flat_hash_table()
        : flat_hash_table(0, Hash{}, KeyEqual{}, Allocator{}) {
    }

    explicit flat_hash_table(
        size_type        BucketHint,
        const Hash &     Hasher = Hash{},
        const KeyEqual & Equal  = KeyEqual{},
        const Allocator &Alloc  = Allocator{})
        : Hasher(Hasher)
      , Equal(Equal)
      , Alloc(Alloc) {
        allocateStorage(BucketHint == 0 ? 16 : BucketHint);
    }

    flat_hash_table(const flat_hash_table &Other)
        : Hasher(Other.Hasher)
      , Equal(Other.Equal)
      , Alloc(Other.Alloc) {
        copyFrom(Other);
    }

    flat_hash_table(flat_hash_table &&Other) noexcept(
        std::allocator_traits<Allocator>::is_always_equal::value)
        : Hasher(std::move(Other.Hasher))
      , Equal(std::move(Other.Equal))
      , Alloc(std::move(Other.Alloc)) {
        stealFrom(std::move(Other));
    }

    ~flat_hash_table() {
        clear();
        deallocateStorage();
    }

    flat_hash_table &operator=(const flat_hash_table &Other) {
        if (this == &Other) {
            return *this;
        }
        copyAssignImpl(Other);
        return *this;
    }

    flat_hash_table &operator=(flat_hash_table &&Other) noexcept(
        propagate_on_container_move_assignment::value || slot_alloc_traits::is_always_equal::value) {
        if (this != &Other) {
            clear();
            deallocateStorage();
            Hasher = std::move(Other.Hasher);
            Equal  = std::move(Other.Equal);
            if constexpr (propagate_on_container_move_assignment::value) {
                Alloc = std::move(Other.Alloc);
                stealFrom(std::move(Other));
            }
            else if constexpr (slot_alloc_traits::is_always_equal::value) {
                stealFrom(std::move(Other));
            }
            else if (Alloc == Other.Alloc) {
                // 分配器相等且不传播: 接管源存储后经"同一"分配器释放, 合法.
                stealFrom(std::move(Other));
            }
            else {
                // 分配器不相等且不传播: 禁止偷取(目标若接管源分配器分配的存储,
                // 释放会交给错误资源). 改为在目标分配器上按元素移动(不可移动时
                // 拷贝)重建, 源表元素逐个销毁并经源分配器释放存储.
                moveAssignMigrate(std::move(Other));
            }
        }
        return *this;
    }

    iterator begin() noexcept {
        iterator It(this, Slots);
        It.skipEmptyForward();
        return It;
    }

    const_iterator begin() const noexcept {
        const_iterator It(this, Slots);
        It.skipEmptyForward();
        return It;
    }

    const_iterator cbegin() const noexcept {
        return begin();
    }

    iterator end() noexcept {
        return iterator(this, BucketCount ? Slots + BucketCount : nullptr);
    }

    const_iterator end() const noexcept {
        return const_iterator(this, BucketCount ? Slots + BucketCount : nullptr);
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
        return slot_alloc_traits::max_size(slot_allocator{Alloc});
    }

    void clear() noexcept {
        for (size_type I = 0; I < BucketCount; ++I) {
            if (isOccupiedSlot(I)) {
                destroySlot(I);
            }
        }
        ElementCount = 0;
        if (Slots) {
            resetGroups();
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
        const auto Slot = static_cast<size_type>(Pos.Current - Slots);
        eraseSlot(Slot);
        iterator Next(this, Slots + Slot);
        Next.skipEmptyForward();
        return Next;
    }

    size_type erase(const key_type &KeyValue) {
        value_type* Found = findSlot(KeyValue);
        if (!Found) [[unlikely]] {
            return 0;
        }
        eraseSlot(static_cast<size_type>(Found - Slots));
        return 1;
    }

    // 按槽位顺序删除 [First, Last)。从右向左删除可保证当前元素以下的每个位置
    // 都不受影响，因此每次删除都命中区间内原本的元素。
    iterator erase(const_iterator First, const_iterator Last) {
        // 空区间（包括移动后空表上的 begin()==end()）直接返回，避免空指针减法。
        if (First == Last) [[unlikely]] {
            return iterator(this, const_cast<value_type *>(Last.Current));
        }
        const auto FirstPos = static_cast<size_type>(First.Current - Slots);
        const auto LastPos  = static_cast<size_type>(Last.Current - Slots);
        for (size_type P = LastPos; P > FirstPos; --P) {
            if (isOccupiedSlot(P - 1)) {
                eraseSlot(P - 1);
            }
        }
        iterator Result(this, Slots + FirstPos);
        Result.skipEmptyForward();
        return Result;
    }

    void swap(flat_hash_table &Other) noexcept(
        std::allocator_traits<Allocator>::is_always_equal::value) {
        using std::swap;
        swap(Hasher, Other.Hasher);
        swap(Equal, Other.Equal);
        if constexpr (propagate_on_container_swap::value) {
            swap(Alloc, Other.Alloc);
        }
        swap(Slots, Other.Slots);
        swap(Groups, Other.Groups);
        swap(BucketCount, Other.BucketCount);
        swap(ElementCount, Other.ElementCount);
        swap(GrowthThreshold, Other.GrowthThreshold);
        swap(MaxLoadFactor, Other.MaxLoadFactor);
    }

    // --------------------------------------------------------------- 查找
    iterator find(const key_type &KeyValue) {
        value_type* Found = findSlot(KeyValue);
        return Found ? iterator(this, Found) : end();
    }

    const_iterator find(const key_type &KeyValue) const {
        const value_type* Found = findSlot(KeyValue);
        return Found ? const_iterator(this, Found) : cend();
    }

    [[nodiscard]] bool contains(const key_type &KeyValue) const {
        return findSlot(KeyValue) != nullptr;
    }

    mapped_type &at(const key_type &KeyValue) {
        value_type* Found = findSlot(KeyValue);
        if (!Found) [[unlikely]] {
            raise<std::out_of_range>("flat_hash_table::at: key not found (size {})", ElementCount);
        }
        return Found->second;
    }

    const mapped_type &at(const key_type &KeyValue) const {
        const value_type* Found = findSlot(KeyValue);
        if (!Found) [[unlikely]] {
            raise<std::out_of_range>("flat_hash_table::at: key not found (size {})", ElementCount);
        }
        return Found->second;
    }

    mapped_type &operator[](const key_type &KeyValue) {
        return tryEmplace(KeyValue).first->second;
    }

    mapped_type &operator[](key_type &&KeyValue) {
        return tryEmplace(std::move(KeyValue)).first->second;
    }

    // ---------------------------------------------------------- 哈希策略
    [[nodiscard]] f32 getLoadFactor() const noexcept {
        return BucketCount
                   ? static_cast<f32>(ElementCount) / static_cast<f32>(BucketCount)
                   : 0.f;
    }

    [[nodiscard]] f32 getMaxLoadFactor() const noexcept {
        return MaxLoadFactor;
    }

    void setMaxLoadFactor(f32 ML) {
        if (!(ML > 0.f && ML <= 1.f)) [[unlikely]] {
            raise<std::out_of_range>("flat_hash_table::setMaxLoadFactor: {} not in (0, 1]", ML);
        }
        MaxLoadFactor = ML;
        updateGrowthThreshold();
    }

    void rehash(size_type Count) {
        Count = (std::max)(Count,
                           static_cast<size_type>(static_cast<double>(ElementCount) / MaxLoadFactor) + 1);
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
        for (size_type I = 0; I < BucketCount; ++I) {
            if (isOccupiedSlot(I) && homeOfSlot(I) == N) {
                ++Count;
            }
        }
        return Count;
    }

    local_iterator begin(size_type N) noexcept {
        local_iterator It(this, Slots, N);
        It.advanceToMatch();
        return It;
    }

    const_local_iterator begin(size_type N) const noexcept {
        const_local_iterator It(this, Slots, N);
        It.advanceToMatch();
        return It;
    }

    const_local_iterator cbegin(size_type N) const noexcept {
        return begin(N);
    }

    local_iterator end(size_type N) noexcept {
        return local_iterator(this, BucketCount ? Slots + BucketCount : nullptr, N);
    }

    const_local_iterator end(size_type N) const noexcept {
        return const_local_iterator(this, BucketCount ? Slots + BucketCount : nullptr, N);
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

    [[nodiscard]] bool isOccupiedSlot(size_type I) const noexcept {
        return Groups[I / GroupSize].get(I % GroupSize) != ctrl_byte_group::EmptyByte;
    }

    [[nodiscard]] size_type homeOfSlot(size_type I) const {
        return hashKey(Slots[I].first) & (BucketCount - 1);
    }

    // ------------------------------------------------------------ 分配
    // 分配槽位数组（值在插入时惰性原地构造）与控制字节组；二者均来自用户分配器。
    void allocateStorage(size_type Count) noexcept(!GHasExceptionsFeature) {
        BucketCount                = roundUpToPowerOfTwo<16>(Count);
        const size_type GroupCount = BucketCount / GroupSize;

        slot_allocator  SA{Alloc};
        group_allocator GA{Alloc};

        value_type*      NewSlots  = nullptr;
        ctrl_byte_group* NewGroups = nullptr;

#if HAS_EXCEPTIONS
        try {
            NewSlots  = slot_alloc_traits::allocate(SA, BucketCount);
            NewGroups = group_alloc_traits::allocate(GA, GroupCount);
            for (size_type I = 0; I < GroupCount; ++I) {
                group_alloc_traits::construct(GA, NewGroups + I); // 默认构造 => 空
            }
        }
        catch (...) {
            if (NewGroups) {
                group_alloc_traits::deallocate(GA, NewGroups, GroupCount);
            }
            if (NewSlots) {
                slot_alloc_traits::deallocate(SA, NewSlots, BucketCount);
            }
            throw;
        }
#else
        // 无异常模式: 分配失败即终止(构造阶段没有可恢复路径)。
        static_assert(std::is_nothrow_default_constructible_v<ctrl_byte_group>);

        NewSlots = tryAllocate(SA, BucketCount);
        if (!NewSlots) {
            raise<std::bad_alloc>("flat_hash_table::allocateStorage: slot allocation failed (count {})", BucketCount);
        }
        NewGroups = tryAllocate(GA, GroupCount);
        if (!NewGroups) {
            slot_alloc_traits::deallocate(SA, NewSlots, BucketCount);
            raise<std::bad_alloc>("flat_hash_table::allocateStorage: group allocation failed (count {})", GroupCount);
        }
        for (size_type I = 0; I < GroupCount; ++I) {
            group_alloc_traits::construct(GA, NewGroups + I);
        }
#endif

        Slots  = NewSlots;
        Groups = NewGroups;
        updateGrowthThreshold();
    }

    void deallocateStorage() noexcept {
        if (Slots) {
            slot_allocator SA{Alloc};
            slot_alloc_traits::deallocate(SA, Slots, BucketCount);
            Slots = nullptr;
        }
        if (Groups) {
            group_allocator GA{Alloc};
            const size_type GroupCount = BucketCount / GroupSize;
            for (size_type I = 0; I < GroupCount; ++I) {
                group_alloc_traits::destroy(GA, Groups + I);
            }
            group_alloc_traits::deallocate(GA, Groups, GroupCount);
            Groups = nullptr;
        }
    }

    void resetGroups() noexcept {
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

    // 槽位生命周期 -----------------------------------------------------------
    template<typename K, typename... Args>
    void constructSlot(size_type Slot, K &&KeyValue, Args &&... Args_) {
        slot_allocator SA{Alloc};
        slot_alloc_traits::construct(SA,
                                     Slots + Slot,
                                     std::piecewise_construct,
                                     std::forward_as_tuple(std::forward<K>(KeyValue)),
                                     std::forward_as_tuple(std::forward<Args>(Args_)...));
    }

    void destroySlot(size_type Slot) noexcept {
        slot_allocator SA{Alloc};
        slot_alloc_traits::destroy(SA, Slots + Slot);
    }

    // 分配器传播策略（经 if constexpr 编译期分派） ------------------
    void copyAssignImpl(const flat_hash_table &Other) {
        if constexpr (propagate_on_container_copy_assignment::value || slot_alloc_traits::is_always_equal::value) {
            // 分配器传播或恒等：直接拷贝构造再交换（强异常保证）。
            flat_hash_table Tmp(Other);
            swap(Tmp);
        }
        else {
            // 保留自身分配器；把 Other 的策略与元素拷贝进临时对象。
            flat_hash_table Tmp(0, Other.Hasher, Other.Equal, Alloc);
            Tmp.copyFrom(Other);
            swap(Tmp);
        }
    }

    // 查找/插入 --------------------------------------------------------------
    value_type *findSlot(const key_type &KeyValue) const {
        // 移动后（BucketCount == 0）表为合法空状态：所有查询都应等价于空表。
        if (BucketCount == 0) [[unlikely]] {
            return nullptr;
        }
        const size_type H          = hashKey(KeyValue);
        const auto      FP         = impl::getFingerprintOf(H);
        const size_type Mask       = BucketCount - 1;
        const size_type GroupCount = BucketCount / GroupSize;
        size_type       Group      = (H & Mask) / GroupSize;
        usize           Start      = (H & Mask) % GroupSize;

        for (size_type Probe = 0; Probe <= GroupCount; ++Probe) {
            const ctrl_byte_group &G    = Groups[Group];
            const mask_type        Tail = impl::getTailMask(Start);

            // 指纹匹配即意味着槽位被占用，因此无需判空。
            mask_type Match = G.matchFingerprint(FP) & Tail;
            while (Match) {
                const auto      Bit  = static_cast<usize>(std::countr_zero(Match));
                const size_type Slot = Group * GroupSize + Bit;
                if (Equal(Slots[Slot].first, KeyValue)) [[likely]] {
                    return Slots + Slot;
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
    std::pair<iterator, bool> tryEmplaceImpl(K &&KeyValue, Args &&... Args_) noexcept(!GHasExceptionsFeature) {
        const size_type H          = hashKey(KeyValue);
        const auto      FP         = impl::getFingerprintOf(H);
        const size_type Mask       = BucketCount - 1;
        const size_type GroupCount = BucketCount / GroupSize;
        size_type       Group      = (H & Mask) / GroupSize;
        usize           Start      = (H & Mask) % GroupSize;

        for (size_type Probe = 0; Probe <= GroupCount; ++Probe) {
            ctrl_byte_group &G    = Groups[Group];
            const mask_type  Tail = impl::getTailMask(Start);

            mask_type Match = G.matchFingerprint(FP) & Tail;
            while (Match) {
                const auto      Bit  = static_cast<usize>(std::countr_zero(Match));
                const size_type Slot = Group * GroupSize + Bit;
                if (Equal(Slots[Slot].first, KeyValue)) {
                    return {iterator{this, Slots + Slot}, false};
                }
                Match &= static_cast<mask_type>(Match - 1);
            }

            if (const mask_type EmptyMask = G.matchEmpty() & Tail) {
                const auto      Bit  = static_cast<usize>(std::countr_zero(EmptyMask));
                const size_type Slot = Group * GroupSize + Bit;
                constructSlot(Slot, std::forward<K>(KeyValue), std::forward<Args>(Args_)...);
                G.set(Bit, FP);
                ++ElementCount;
                return {iterator{this, Slots + Slot}, true};
            }

            Group = (Group + 1) & (GroupCount - 1);
            Start = 0;
        }
        raise<std::overflow_error>("flat_hash_table::tryEmplace: no empty slot (buckets {}, size {})",
                                   BucketCount, ElementCount);
    }

    // --------------------------------------------------------------- 删除
    // 向后移位删除：左移值以填补空洞（noexcept 可移动则移动，否则拷贝），并销毁
    // 末尾的被移动源值。不释放内存、不留墓碑。
    // Key 为 const 使槽位不能整体赋值: 移位改为 "构造临时值 → 销毁目标槽 →
    // 迁入", 构造临时失败时表结构不变(仅多一份临时拷贝).
    void eraseSlot(size_type Slot) {
        slot_allocator  SA{Alloc};
        const size_type Mask = BucketCount - 1;

        size_type I = Slot;
        size_type J = (Slot + 1) & Mask;
        while (isOccupiedSlot(J)) {
            const size_type JH   = hashKey(Slots[J].first);
            const size_type Home = JH & Mask;
            if (((I - Home) & Mask) < ((J - Home) & Mask)) {
                // 先构造临时值(此步可能抛: 表结构未变), 再销毁目标槽并迁入.
                value_type Tmp(std::move_if_noexcept(Slots[J]));
                destroySlot(I);
                try {
                    slot_alloc_traits::construct(SA, Slots + I, std::move_if_noexcept(Tmp));
                }
                catch (...) {
                    // 仅"移动与拷贝皆可能抛"的 copy 路径可达: 此时源槽 Slots[J]
                    // 仍完好, 从其复制恢复目标槽, 保持"占用槽必有对象"不变式后
                    // 再抛出(恢复本身再失败则按容器惯例终止).
                    slot_alloc_traits::construct(SA, Slots + I, Slots[J]);
                    throw;
                }
                Groups[impl::getGroupIndexOf(I)].set(impl::getSlotInGroup(I), impl::getFingerprintOf(JH));
                I = J;
            }
            J = (J + 1) & Mask;
        }
        destroySlot(I);
        Groups[impl::getGroupIndexOf(I)].set(impl::getSlotInGroup(I), ctrl_byte_group::EmptyByte);
        --ElementCount;
    }

    // ---------------------------------------------------------------- 重哈希
    void rehashImpl(size_type NewBucketCount) noexcept(!GHasExceptionsFeature) {
        NewBucketCount                = impl::roundupPowerOfTwo(NewBucketCount);
        const size_type NewGroupCount = NewBucketCount / GroupSize;

        slot_allocator  SA{Alloc};
        group_allocator GA{Alloc};

        value_type*      NewSlots  = nullptr;
        ctrl_byte_group* NewGroups = nullptr;

#if HAS_EXCEPTIONS
        try {
            NewSlots  = slot_alloc_traits::allocate(SA, NewBucketCount);
            NewGroups = group_alloc_traits::allocate(GA, NewGroupCount);
            for (size_type I = 0; I < NewGroupCount; ++I) {
                group_alloc_traits::construct(GA, NewGroups + I);
            }
        }
        catch (...) {
            if (NewGroups) {
                group_alloc_traits::deallocate(GA, NewGroups, NewGroupCount);
            }
            if (NewSlots) {
                slot_alloc_traits::deallocate(SA, NewSlots, NewBucketCount);
            }
            throw;
        }

        try {
            const size_type NewMask = NewBucketCount - 1;
            for (size_type I = 0; I < BucketCount; ++I) {
                if (!isOccupiedSlot(I)) {
                    continue;
                }
                const size_type H = hashKey(Slots[I].first);
                size_type       S = H & NewMask;
                while (NewGroups[S / GroupSize].get(S % GroupSize) != ctrl_byte_group::EmptyByte) {
                    S = (S + 1) & NewMask;
                }
                slot_alloc_traits::construct(SA, NewSlots + S, std::move_if_noexcept(Slots[I]));
                NewGroups[S / GroupSize].set(S % GroupSize, impl::getFingerprintOf(H));
            }
        }
        catch (...) {
            // 新组的控制字节精确记录了哪些新槽位已被构造。
            for (size_type I = 0; I < NewBucketCount; ++I) {
                if (NewGroups[I / GroupSize].get(I % GroupSize) != ctrl_byte_group::EmptyByte) {
                    slot_alloc_traits::destroy(SA, NewSlots + I);
                }
            }
            for (size_type I = 0; I < NewGroupCount; ++I) {
                group_alloc_traits::destroy(GA, NewGroups + I);
            }
            group_alloc_traits::deallocate(GA, NewGroups, NewGroupCount);
            slot_alloc_traits::deallocate(SA, NewSlots, NewBucketCount);
            throw;
        }
#else
        // 无异常模式：所有可能失败的依赖必须在编译期 nothrow。
        static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                      "rehash requires noexcept hashKey when exceptions are disabled");
        static_assert(std::is_nothrow_default_constructible_v<ctrl_byte_group>);

        size_type ConstructedGroups = 0;

        NewSlots = tryAllocate(SA, NewBucketCount);
        if (!NewSlots) {
            raise<std::bad_alloc>("flat_hash_table::rehash: slot allocation failed (count {})", NewBucketCount);
        }
        NewGroups = tryAllocate(GA, NewGroupCount);
        if (!NewGroups) {
            slot_alloc_traits::deallocate(SA, NewSlots, NewBucketCount);
            raise<std::bad_alloc>("flat_hash_table::rehash: group allocation failed (count {})", NewGroupCount);
        }
        for (; ConstructedGroups < NewGroupCount; ++ConstructedGroups) {
            group_alloc_traits::construct(GA, NewGroups + ConstructedGroups);
        }

        const size_type NewMask = NewBucketCount - 1;
        for (size_type I = 0; I < BucketCount; ++I) {
            if (!isOccupiedSlot(I)) {
                continue;
            }
            const size_type H = hashKey(Slots[I].first); // static_assert 已保证 nothrow
            size_type       S = H & NewMask;
            while (NewGroups[S / GroupSize].get(S % GroupSize) != ctrl_byte_group::EmptyByte) {
                S = (S + 1) & NewMask;
            }
            slot_alloc_traits::construct(SA, NewSlots + S, std::move_if_noexcept(Slots[I]));
            NewGroups[S / GroupSize].set(S % GroupSize, impl::getFingerprintOf(H));
        }
#endif

        // 提交：销毁旧值、交换数组、释放旧存储。
        value_type*      OldSlots      = Slots;
        ctrl_byte_group* OldGroups     = Groups;
        const size_type  OldCount      = BucketCount;
        const size_type  OldGroupCount = OldCount / GroupSize;

        for (size_type I = 0; I < OldCount; ++I) {
            if (isOccupiedSlot(I)) {
                slot_alloc_traits::destroy(SA, Slots + I);
            }
        }

        Slots       = NewSlots;
        Groups      = NewGroups;
        BucketCount = NewBucketCount;
        updateGrowthThreshold();

        for (size_type I = 0; I < OldGroupCount; ++I) {
            group_alloc_traits::destroy(GA, OldGroups + I);
        }
        group_alloc_traits::deallocate(GA, OldGroups, OldGroupCount);
        slot_alloc_traits::deallocate(SA, OldSlots, OldCount);
    }

    void ensureCapacityForInsert() {
        if (ElementCount + 1 > GrowthThreshold) [[unlikely]] {
            rehashImpl(BucketCount >= (std::numeric_limits<size_type>::max() >> 1)
                           ? BucketCount
                           : BucketCount * 2);
        }
    }

    // ------------------------------------------------------------- 所有权
    void copyFrom(const flat_hash_table &Other) {
#if !HAS_EXCEPTIONS
        static_assert(std::is_nothrow_invocable_v<Hash &, const Key &>,
                      "copyFrom requires noexcept hashKey when exceptions are disabled");
#endif
        allocateStorage(Other.BucketCount == 0 ? 16 : Other.BucketCount);
        // 失败回滚: 构造中抛异常时销毁已构造元素并释放存储, 异常继续传播.
        auto rollback = scope_fail([this] {
            clear();
            deallocateStorage();
        });
        slot_allocator SA{Alloc};
        for (size_type I = 0; I < Other.BucketCount; ++I) {
            if (!Other.isOccupiedSlot(I)) {
                continue;
            }
            const size_type H    = hashKey(Other.Slots[I].first);
            size_type       Slot = H & (BucketCount - 1);
            while (isOccupiedSlot(Slot)) {
                Slot = (Slot + 1) & (BucketCount - 1);
            }
            slot_alloc_traits::construct(SA, Slots + Slot, Other.Slots[I]);
            Groups[impl::getGroupIndexOf(Slot)].set(impl::getSlotInGroup(Slot), impl::getFingerprintOf(H));
            ++ElementCount;
        }
    }

    void stealFrom(flat_hash_table &&Other) noexcept {
        Slots           = Other.Slots;
        Groups          = Other.Groups;
        BucketCount     = Other.BucketCount;
        ElementCount    = Other.ElementCount;
        GrowthThreshold = Other.GrowthThreshold;
        MaxLoadFactor   = Other.MaxLoadFactor;

        Other.Slots           = nullptr;
        Other.Groups          = nullptr;
        Other.BucketCount     = 0;
        Other.ElementCount    = 0;
        Other.GrowthThreshold = 0;
    }

    // 移动赋值 · 分配器不相等且不传播: 在目标分配器上重建存储并按元素移动
    // (不可移动时拷贝)迁入; 源表元素逐个销毁、源存储经源分配器释放 —— 与
    // 标准容器的 POCMA=false 语义一致, 杜绝跨分配器偷取导致的错误释放.
    void moveAssignMigrate(flat_hash_table &&Other) {
        allocateStorage(Other.BucketCount == 0 ? 16 : Other.BucketCount);
        // 失败回滚: 清理目标表(源表未受影响, 保持强保证), 异常继续传播.
        auto rollback = scope_fail([this] {
            clear();
            deallocateStorage();
        });
        slot_allocator SA{Alloc};
        for (size_type I = 0; I < Other.BucketCount; ++I) {
            if (!Other.isOccupiedSlot(I)) {
                continue;
            }
            const size_type H    = hashKey(Other.Slots[I].first);
            size_type       Slot = H & (BucketCount - 1);
            while (isOccupiedSlot(Slot)) {
                Slot = (Slot + 1) & (BucketCount - 1);
            }
            slot_alloc_traits::construct(SA, Slots + Slot, std::move_if_noexcept(Other.Slots[I]));
            Groups[impl::getGroupIndexOf(Slot)].set(impl::getSlotInGroup(Slot), impl::getFingerprintOf(H));
            ++ElementCount;
        }
        Other.clear();             // 经源分配器销毁全部元素
        Other.deallocateStorage(); // 经源分配器释放存储
    }

private:
    Hash      Hasher;
    KeyEqual  Equal;
    Allocator Alloc;

    value_type*      Slots           = nullptr; // 连续值存储，惰性构造
    ctrl_byte_group* Groups          = nullptr; // 16 槽控制字节组
    size_type        BucketCount     = 0;
    size_type        ElementCount    = 0;
    size_type        GrowthThreshold = 0;
    f32              MaxLoadFactor   = 0.875f;
};
}


#endif //PEBBLE_SANDBOX_FLAT_HASH_TABLE_HPP

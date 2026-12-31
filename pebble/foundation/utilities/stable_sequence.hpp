#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include <foundation/common.hpp>
#include <foundation/exception.hpp>


namespace pebble::foundation {
namespace impl{
/**
 * @brief 单值的对齐原始存储。
 * @notice 避免使用已废弃的 std::aligned_storage。
 */
template<typename Type>
struct aligned_storage {
    alignas(Type) unsigned char Bytes[sizeof(Type)];
};

// @brief 取得存储的原始指针（未 launder），用于 placement 构造。
template<typename Type>
Type *getRawStoragePointer(aligned_storage<Type> &Storage) {
    return reinterpret_cast<Type *>(Storage.Bytes);
}

// @brief 取得存储的原始指针（未 launder）的 const 重载。
template<typename Type>
Type const *getRawStoragePointer(aligned_storage<Type> const &Storage) {
    return reinterpret_cast<Type const *>(Storage.Bytes);
}

// @brief 取得存活对象的指针。
// @notice 经 std::launder 清洗指针。
template<typename Type>
Type *getObjectPointer(aligned_storage<Type> &Storage) {
    return std::launder(getRawStoragePointer(Storage));
}

// @brief 取得存活对象的指针的 const 重载。
template<typename Type>
Type const *getObjectPointer(aligned_storage<Type> const &Storage) {
    return std::launder(getRawStoragePointer(Storage));
}

// @brief 在存储中原地构造值，转发参数。
// @param Storage 目标存储
// @param Arguments 转发给 Type 构造函数的参数
// @return 构造出的对象指针
template<typename Type, typename... Args>
Type *constructInStorage(aligned_storage<Type> &Storage, Args &&... Arguments) {
    return std::construct_at(getRawStoragePointer(Storage),
                             std::forward<Args>(Arguments)...);
}

// @brief 销毁存储中的值。
template<typename Type>
void destroyInStorage(aligned_storage<Type> &Storage) {
    std::destroy_at(getObjectPointer(Storage));
}

/**
 * @brief 非平凡类型的槽位：对齐存储 + 占用标志。
 * @notice 特殊成员函数拥有所存值的生命周期，使底层容器可以安全地
 *         重分配/移动/删除槽位，而无需我们管理其原始内存。
 */
template<typename Type>
struct slot {
    aligned_storage<Type> Storage;
    bool                 IsOccupied;

    // @notice 不初始化 Storage（避免零填充 sizeof(Type) 字节）；Storage 仅在
    //         placement-new 之后才被读取。
    slot() : IsOccupied(false) {
    }

    slot(slot const &Other) : IsOccupied(false) {
        if (Other.IsOccupied) {
            constructInStorage(Storage, *getObjectPointer(Other.Storage));
            IsOccupied = true;
        }
    }

    slot(slot &&Other)
        noexcept(std::is_nothrow_move_constructible_v<Type>)
        : IsOccupied(Other.IsOccupied) {
        // @notice 采用标准移动语义：源保留其（被移动后的）值，不销毁源。这样
        //         std::array<slot> 等容器的默认移动才能保持源对象内部一致
        //         （不再出现“槽位已空但计数未复位”的矛盾状态）。
        if (Other.IsOccupied) {
            constructInStorage(Storage,
                               std::move(*getObjectPointer(Other.Storage)));
        }
    }

    ~slot() {
        if (IsOccupied) {
            destroyInStorage(Storage);
        }
    }

    slot &operator=(slot const &Other) {
        if (this != &Other) {
            if (IsOccupied) {
                destroyInStorage(Storage);
                IsOccupied = false;
            }
            if (Other.IsOccupied) {
                constructInStorage(Storage, *getObjectPointer(Other.Storage));
                IsOccupied = true;
            }
        }
        return *this;
    }

    slot &operator=(slot &&Other)
        noexcept(std::is_nothrow_move_constructible_v<Type>) {
        if (this != &Other) {
            if (IsOccupied) {
                destroyInStorage(Storage);
                IsOccupied = false;
            }
            if (Other.IsOccupied) {
                constructInStorage(Storage, std::move(*getObjectPointer(Other.Storage)));
                IsOccupied = true;
            }
        }
        return *this;
    }
};

/**
 * @brief 平凡可拷贝类型的紧凑槽位：仅纯对齐存储，占用标志外置于位图。
 * @notice 该类型平凡可拷贝，容器重分配时的按位复制天然安全。
 */
template<typename Type>
struct compact_slot {
    aligned_storage<Type> Storage;

    // @notice 空默认构造：不初始化 Storage（避免零填充）；该类型仍平凡可拷贝。
    compact_slot() {
    }
};

/**
 * @brief 依据 Type 是否为平凡可拷贝类型选择槽位表示。
 */
template<typename Type>
struct slot_selector {
    using type = std::conditional_t<std::is_trivially_copyable_v<Type>, compact_slot<Type>, slot<Type> >;
};

/**
 * @brief 检测容器是否提供 shrink_to_fit。
 * @notice std::vector 提供，std::deque 不提供。
 */
template<typename Container, typename = void>
struct HasShrinkToFit : std::false_type {
};

template<typename Container>
struct HasShrinkToFit<Container, decltype(void(std::declval<Container &>().shrink_to_fit()))> : std::true_type {
};

/**
 * @brief 检测容器是否可增长（提供 emplace_back）。
 * @notice 用于在编译期识别 std::array 等定长容器并给出明确提示。
 */
template<typename Container, typename = void>
struct HasEmplaceBack : std::false_type {
};

template<typename Container>
struct HasEmplaceBack<Container, decltype(void(std::declval<Container &>().emplace_back()))> : std::true_type {
};
} // namespace impl

/**
 * @brief 主模板：使用随机访问容器（std::vector、std::deque、std::array 等）
 *        作为底层存储，槽位以下标寻址。
 */
template<typename Type,
         typename Allocator = std::allocator<Type>,
         template <typename, typename> class Container = std::vector>
class stable_sequence {
private:
    using slot_type                      = typename impl::slot_selector<Type>::type;
    using slot_allocator                 = typename std::allocator_traits<Allocator>::template rebind_alloc<slot_type>;
    using allocator_traits                    = std::allocator_traits<Allocator>;
    static constexpr bool IsTrivialType = std::is_trivially_copyable_v<Type>;

public:
    using allocator_type  = Allocator;
    using value_type      = Type;
    using container_type  = Container<slot_type, slot_allocator>;
    using size_type       = typename container_type::size_type;
    using difference_type = typename container_type::difference_type;
    using reference       = value_type &;
    using const_reference = value_type const &;
    using pointer         = value_type *;
    using const_pointer   = value_type const *;

    class const_iterator;
    class iterator;

    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    // @notice 主模板要求随机访问序列容器。
    static_assert(
                  std::is_same_v<
                      typename container_type::iterator::iterator_category,
                      std::random_access_iterator_tag>,
                  "stable_sequence 主模板要求随机访问序列容器（std::vector、std::deque）。"
                  "节点型容器请使用 std::list 偏特化。");
    // @notice 主模板要求可增长容器（std::array 为定长容器，不受支持）。
    static_assert(
                  impl::HasEmplaceBack<container_type>::value,
                  "stable_sequence 主模板要求可增长的容器；std::array 为定长容器，不受支持。"
                  "请改用 std::vector/std::deque，或使用专用的定长对象池。");

private:
    using freelist_allocator = typename allocator_traits::template rebind_alloc<size_type>;
    using freelist_type      = std::vector<size_type, freelist_allocator>;

    using propagate_on_container_copy_assignment = typename allocator_traits::propagate_on_container_copy_assignment;
    using propagate_on_container_move_assignment = typename allocator_traits::propagate_on_container_move_assignment;
    using propagate_on_container_swap           = typename allocator_traits::propagate_on_container_swap;
    using is_always_equal             = typename allocator_traits::is_always_equal;

    // ------------------------------------------------------------------ //
    // 迭代器（双向；跳过空闲槽位）。                                     //
    // ------------------------------------------------------------------ //
public:
    // @brief 可变元素的双向迭代器。
    class iterator {
        friend class stable_sequence;
        friend class const_iterator;

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type        = stable_sequence::value_type;
        using difference_type   = stable_sequence::difference_type;
        using pointer           = stable_sequence::pointer;
        using reference         = stable_sequence::reference;

        iterator() : Owner(nullptr)
                 , Index(0) {
        }

        reference operator*() const {
            return *impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        pointer operator->() const {
            return impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        iterator &operator++() {
            advanceToNextOccupied();
            return *this;
        }

        iterator operator++(i32) {
            iterator Temp(*this);
            ++*this;
            return Temp;
        }

        iterator &operator--() {
            retreatToPreviousOccupied();
            return *this;
        }

        iterator operator--(i32) {
            iterator Temp(*this);
            --*this;
            return Temp;
        }

        bool operator==(iterator const &Rhs) const {
            return Owner == Rhs.Owner && Index == Rhs.Index;
        }

        bool operator!=(iterator const &Rhs) const {
            return !(*this == Rhs);
        }

        // @brief 与 const_iterator 的交叉比较（const_iterator 完整后于类外定义）。
        bool operator==(const_iterator const &Rhs) const;

        bool operator!=(const_iterator const &Rhs) const;

    private:
        iterator(stable_sequence* InOwner, size_type InIndex)
            : Owner(InOwner)
          , Index(InIndex) {
        }

        void advanceToNextOccupied() {
            do {
                ++Index;
            }
            while (Index < Owner->Slots.size() && !Owner->isOccupied(Index));
        }

        void retreatToPreviousOccupied() {
            do {
                --Index;
            }
            while (Index != static_cast<size_type>(-1) && !Owner->isOccupied(Index));
        }

        stable_sequence* Owner;
        size_type   Index;
    };

    // @brief 只读元素的双向迭代器。
    class const_iterator {
        friend class stable_sequence;
        friend class iterator;

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type        = stable_sequence::value_type;
        using difference_type   = stable_sequence::difference_type;
        using pointer           = stable_sequence::const_pointer;
        using reference         = stable_sequence::const_reference;

        const_iterator() : Owner(nullptr)
                       , Index(0) {
        }

        // @brief 由可变迭代器隐式转换（iterator 完整后于类外定义）。
        const_iterator(iterator const &Other);

        reference operator*() const {
            return *impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        pointer operator->() const {
            return impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        const_iterator &operator++() {
            advanceToNextOccupied();
            return *this;
        }

        const_iterator operator++(i32) {
            const_iterator Temp(*this);
            ++*this;
            return Temp;
        }

        const_iterator &operator--() {
            retreatToPreviousOccupied();
            return *this;
        }

        const_iterator operator--(i32) {
            const_iterator Temp(*this);
            --*this;
            return Temp;
        }

        bool operator==(const_iterator const &Rhs) const {
            return Owner == Rhs.Owner && Index == Rhs.Index;
        }

        bool operator!=(const_iterator const &Rhs) const {
            return !(*this == Rhs);
        }

        bool operator==(iterator const &Rhs) const {
            return Owner == Rhs.Owner && Index == Rhs.Index;
        }

        bool operator!=(iterator const &Rhs) const {
            return !(*this == Rhs);
        }

    private:
        const_iterator(stable_sequence const* InOwner, size_type InIndex)
            : Owner(InOwner)
          , Index(InIndex) {
        }

        void advanceToNextOccupied() {
            do {
                ++Index;
            }
            while (Index < Owner->Slots.size() && !Owner->isOccupied(Index));
        }

        void retreatToPreviousOccupied() {
            do {
                --Index;
            }
            while (Index != static_cast<size_type>(-1) && !Owner->isOccupied(Index));
        }

        stable_sequence const* Owner;
        size_type         Index;
    };

    // ------------------------------------------------------------------ //
    // 构造 / 析构 / 赋值。                                                 //
    // ------------------------------------------------------------------ //
public:
    stable_sequence()
        : PoolAllocator(Allocator())
      , Slots(slot_allocator(PoolAllocator))
      , FreeSlots(freelist_allocator(PoolAllocator))
      , LiveSize(0) {
    }

    explicit stable_sequence(Allocator const &Alloc)
        : PoolAllocator(Alloc)
      , Slots(slot_allocator(PoolAllocator))
      , FreeSlots(freelist_allocator(PoolAllocator))
      , LiveSize(0) {
    }

    // @brief 构造 Count 个默认插入的元素。
    explicit stable_sequence(size_type Count)
        : stable_sequence(Allocator()) {
        for (size_type I = 0; I < Count; ++I)
            emplaceBack();
    }

    // @brief 构造 Count 个 Value 的副本。
    stable_sequence(size_type Count, const_reference Value)
        : stable_sequence(Allocator()) {
        for (size_type I = 0; I < Count; ++I)
            emplaceBack(Value);
    }

    stable_sequence(size_type Count, const_reference Value, Allocator const &Alloc)
        : stable_sequence(Alloc) {
        for (size_type I = 0; I < Count; ++I) {
            emplaceBack(Value);
        }
    }

    // @brief 由区间 [First, Last) 构造。
    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    stable_sequence(InputIterator First, InputIterator Last)
        : stable_sequence(Allocator()) {
        appendRange(First, Last);
    }

    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    stable_sequence(InputIterator First, InputIterator Last, Allocator const &Alloc)
        : stable_sequence(Alloc) {
        appendRange(First, Last);
    }

    // @brief 由初始化列表构造。
    stable_sequence(std::initializer_list<value_type> Init)
        : stable_sequence(Allocator()) {
        appendRange(Init.begin(), Init.end());
    }

    stable_sequence(std::initializer_list<value_type> Init, Allocator const &Alloc)
        : stable_sequence(Alloc) {
        appendRange(Init.begin(), Init.end());
    }

    // @brief 拷贝构造。
    // @notice 分配器经 select_on_container_copy_construction 获取。
    stable_sequence(stable_sequence const &Other)
        : PoolAllocator(allocator_traits::select_on_container_copy_construction(Other.PoolAllocator))
        , Slots(slot_allocator(PoolAllocator))
        , FreeSlots(freelist_allocator(PoolAllocator))
        , LiveSize(0) {
        copyElementsFrom(Other);
    }

    // @brief 移动构造（分配器可无异常移动时为 noexcept）。
    stable_sequence(stable_sequence &&Other)
        noexcept(std::is_nothrow_move_constructible_v<Allocator>)
        : PoolAllocator(std::move(Other.PoolAllocator))
        , Slots(std::move(Other.Slots))
        , Occupied(std::move(Other.Occupied))
        , FreeSlots(std::move(Other.FreeSlots))
        , LiveSize(Other.LiveSize) {
        Other.LiveSize = 0;
    }

    ~stable_sequence() = default;

    // @brief 拷贝赋值，遵循 propagate_on_container_copy_assignment。
    stable_sequence &operator=(stable_sequence const &Other) {
        if (this != &Other) {
            copyAssignImpl(Other);
        }
        return *this;
    }

    // @brief 移动赋值，遵循 propagate_on_container_move_assignment。
    stable_sequence &operator=(stable_sequence &&Other)
        noexcept(propagate_on_container_move_assignment::value || is_always_equal::value) {
        moveAssignImpl(std::move(Other));
        return *this;
    }

    stable_sequence &operator=(std::initializer_list<value_type> Init) {
        assign(Init);
        return *this;
    }

    // @brief 返回分配器副本。
    allocator_type get_allocator() const {
        return PoolAllocator;
    }

    // ------------------------------------------------------------------ //
    // 元素访问。                                                          //
    // ------------------------------------------------------------------ //
    // @brief 带边界检查的元素访问，越界抛 std::out_of_range。
    // @param Pos 逻辑下标（第 Pos 个有效元素）
    reference at(size_type Pos) {
        return (*this)[Pos];
    }

    const_reference at(size_type Pos) const {
        return (*this)[Pos];
    }

    // @brief 元素访问（第 Pos 个有效元素）；越界抛 std::out_of_range。
    // @notice 与 std::vector 不同，本 operator[] 做边界检查，避免越界 UB；
    //         复杂度为 O(k)，k 为前导空洞数。
    reference operator[](size_type Pos) {
        return const_cast<reference>(static_cast<stable_sequence const &>(*this)[Pos]);
    }

    const_reference operator[](size_type Pos) const {
        checkIndex(Pos);
        return *impl::getObjectPointer(Slots[findNthOccupied(Pos)].Storage);
    }

    reference front() {
        checkNotEmpty();
        return *impl::getObjectPointer(Slots[findFirstOccupied()].Storage);
    }

    const_reference front() const {
        checkNotEmpty();
        return *impl::getObjectPointer(Slots[findFirstOccupied()].Storage);
    }

    reference back() {
        checkNotEmpty();
        return *impl::getObjectPointer(Slots[findLastOccupied()].Storage);
    }

    const_reference back() const {
        checkNotEmpty();
        return *impl::getObjectPointer(Slots[findLastOccupied()].Storage);
    }
    
    iterator begin() {
        return iterator(this, findFirstOccupied());
    }

    const_iterator begin() const {
        return const_iterator(this, findFirstOccupied());
    }

    const_iterator cbegin() const {
        return const_iterator(this, findFirstOccupied());
    }

    iterator end() {
        return iterator(this, Slots.size());
    }

    const_iterator end() const {
        return const_iterator(this, Slots.size());
    }

    const_iterator cend() const {
        return const_iterator(this, Slots.size());
    }

    reverse_iterator rbegin() {
        return reverse_iterator(end());
    }

    const_reverse_iterator rbegin() const {
        return const_reverse_iterator(end());
    }

    const_reverse_iterator crbegin() const {
        return const_reverse_iterator(cend());
    }


    reverse_iterator rend() {
        return reverse_iterator(begin());
    }

    const_reverse_iterator rend() const {
        return const_reverse_iterator(begin());
    }

    const_reverse_iterator crend() const {
        return const_reverse_iterator(cbegin());
    }

    // ------------------------------------------------------------------ //
    // 容量                                                              //
    // ------------------------------------------------------------------ //
    [[nodiscard]] bool empty() const {
        return LiveSize == 0;
    }

    // @brief 有效元素个数。
    size_type size() const {
        return LiveSize;
    }

    size_type max_size() const {
        // @notice 平凡类型还受占用位图容量约束; 统一取三者下界.
        return std::min(Slots.max_size(),
                        std::min(FreeSlots.max_size(), Occupied.max_size()));
    }

    // @brief 槽位总数（占用 + 空闲），即底层存储大小。
    size_type capacity() const {
        return Slots.size();
    }

    // @brief 可复用的空闲槽位数。
    size_type getFreeCount() const {
        return Slots.size() - LiveSize;
    }

    // @brief 确保底层存储至少容纳 NewCapacity 个槽位（不构造元素）。
    // @param NewCapacity 目标槽位总数
    void reserve(size_type NewCapacity) {
        size_type OldSize     = Slots.size();
        size_type OldFreeSize = FreeSlots.size();
        // @notice 增长中途抛异常时回滚到调用前状态, 避免平凡类型的占用位图
        //         与槽位存储长度失配(基本保证).
        auto Rollback = fail_guard([this, OldSize, OldFreeSize] {
            while (FreeSlots.size() > OldFreeSize) {
                FreeSlots.pop_back();
            }
            while (Slots.size() > OldSize) {
                Slots.pop_back();
            }
            resizeOccupied();
        });
        while (Slots.size() < NewCapacity) {
            Slots.emplace_back();
        }

        // @notice 新增槽位逆序入栈，使 LIFO 弹出为正向（旧槽位 -> 新槽位）。
        for (size_type I = Slots.size(); I > OldSize; --I) {
            FreeSlots.push_back(I - 1);
        }
        resizeOccupied();
    }

    // @brief 将被占用的槽位压实到前部并丢弃空闲槽位。
    // @notice 异常保证: 可拷贝类型走复制路径 —— 复制抛异常时临时池析构、
    //         原池不动(强保证); 仅可移动类型走移动路径 —— 中途移动抛异常时
    //         原池前段元素已处于 moved-from 状态, 仅提供基本保证(不泄漏、
    //         容器仍可用, 但业务值可能已变)。压实会改变物理槽位下标, 因此
    //         getSlotIndex 得到的既有句柄在本调用后失效。
    void shrink() {
        if (FreeSlots.empty()) {
            callShrinkToFit(Slots);
            return;
        }
        stable_sequence Temp(PoolAllocator);
        Temp.reserve(LiveSize);
        if constexpr (std::is_copy_constructible_v<value_type>) {
            // 可拷贝: 复制压实(复制抛异常时原池不变, 强异常保证成立).
            for (iterator It = begin(); It != end(); ++It) {
                Temp.emplaceBack(*It);
            }
        }
        else {
            // 仅可移动: 移动压实(基本保证, 见 @notice).
            for (iterator It = begin(); It != end(); ++It) {
                Temp.emplaceBack(std::move(*It));
            }
        }
        swap(Temp);
        callShrinkToFit(Slots);
    }

    // ------------------------------------------------------------------ //
    // 修改器。                                                            //
    // ------------------------------------------------------------------ //
    // @brief 清空所有元素（保留容量，不回收内存）。
    void clear() {
        for (size_type I = 0; I < Slots.size(); ++I) {
            if (isOccupied(I)) {
                impl::destroyInStorage(Slots[I].Storage);
                setOccupied(I, false);
            }
        }
        LiveSize = 0;
        FreeSlots.clear();
        FreeSlots.reserve(Slots.size());
        // @notice 逆序入栈，使后续 fill/append 为正向（槽位 0,1,2,...）。
        for (size_type I = Slots.size(); I > 0; --I) {
            FreeSlots.push_back(I - 1);
        }
    }

    void push(const_reference Value) {
        emplaceBack(Value);
    }

    void push(value_type &&Value) {
        emplaceBack(std::move(Value));
    }

    // @brief 原地构造新元素，优先复用空闲槽位。
    // @param Arguments 转发给 value_type 构造函数的参数
    // @return 新元素的引用
    // @notice 构造抛异常时回滚（槽位保持空闲），保证强异常安全。
    template<typename... Args>
    reference emplaceBack(Args &&... Arguments) {
        return *impl::getObjectPointer(Slots[emplaceIntoFreeSlot(std::forward<Args>(Arguments)...)].Storage);
    }

    // @brief 追加元素并返回指向它的迭代器（稳定，可作为外部映射句柄）。
    // @param Value 追加的值
    // @return 指向新元素的迭代器
    // @notice 结合 getSlotIndex 可实现 Key -> SlotId -> Value 映射。
    iterator append(const_reference Value) {
        return iterator(this, emplaceIntoFreeSlot(Value));
    }

    iterator append(value_type &&Value) {
        return iterator(this, emplaceIntoFreeSlot(std::move(Value)));
    }

    // @brief 删除最后一个有效元素；空池抛 std::out_of_range。
    void popBack() {
        checkNotEmpty();
        size_type Last = findLastOccupied();
        erase(const_iterator(this, Last));
    }

    // @brief 删除单个元素（墓碑式，O(1)，不搬移）。
    // @param Pos 指向待删元素的迭代器
    // @return 指向被删元素之后下一个有效元素的迭代器
    // @notice 无效迭代器（end()、空闲槽位、其它池）抛 std::out_of_range。
    iterator erase(const_iterator Pos) {
        validateErase(Pos);
        size_type Index   = Pos.Index;
        slot_type &SlotRef = Slots[Index];
        impl::destroyInStorage(SlotRef.Storage);
        setOccupied(Index, false);
        FreeSlots.push_back(Index);
        --LiveSize;
        return iterator(this, findNextOccupied(Index));
    }

    // @brief 删除区间 [First, Last)（O(区间)，不搬移）。
    iterator erase(const_iterator First, const_iterator Last) {
        validateEraseRange(First, Last);
        size_type Stop = Last.Index;
        for (size_type Index = First.Index; Index < Stop; ++Index) {
            if (isOccupied(Index)) {
                impl::destroyInStorage(Slots[Index].Storage);
                setOccupied(Index, false);
                FreeSlots.push_back(Index);
                --LiveSize;
            }
        }
        return iterator(this, Stop);
    }

    // @brief 调整有效元素个数；增长时默认插入。
    void resize(size_type Count) {
        while (LiveSize < Count) {
            emplaceBack();
        }
        while (LiveSize > Count) {
            popBack();
        }
    }

    // @brief 调整有效元素个数；增长时插入 Value 的副本。
    void resize(size_type Count, const_reference Value) {
        while (LiveSize < Count) {
            emplaceBack(Value);
        }
        while (LiveSize > Count) {
            popBack();
        }
    }

    // @brief 以 Count 个 Value 副本重新赋值。
    void assign(size_type Count, const_reference Value) {
        Slots.clear();
        FreeSlots.clear();
        resizeOccupied();
        LiveSize = 0;
        for (size_type I = 0; I < Count; ++I) {
            emplaceBack(Value);
        }
    }

    // @brief 以区间 [First, Last) 重新赋值。
    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    void assign(InputIterator First, InputIterator Last) {
        Slots.clear();
        FreeSlots.clear();
        resizeOccupied();
        LiveSize = 0;
        appendRange(First, Last);
    }

    void assign(std::initializer_list<value_type> Init) {
        assign(Init.begin(), Init.end());
    }

    // @brief 从区间 [First, Last) 批量刷入元素，复用空闲槽位（不触发池内存分配）。
    // @param First, Last 输入区间
    // @return 刷入的元素个数
    // @notice 空闲槽位不足时抛 std::length_error（已刷入的部分保留）。
    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    size_type fill(InputIterator First, InputIterator Last) {
        size_type Count = 0;
        for (; First != Last; ++First) {
            fillOneElement(*First);
            ++Count;
        }
        return Count;
    }

    // @brief 批量刷入 Count 个 Value 副本，复用空闲槽位（不触发池内存分配）。
    // @param Count 刷入个数
    // @param Value 刷入的值
    // @return 刷入的元素个数
    size_type fill(size_type Count, const_reference Value) {
        for (size_type I = 0; I < Count; ++I) {
            fillOneElement(Value);
        }
        return Count;
    }

    // @brief 交换内容（分配器仅在 propagate_on_container_swap 为真时交换）。
    void swap(stable_sequence &Other) {
        if constexpr (propagate_on_container_swap::value) {
            using std::swap;
            swap(PoolAllocator, Other.PoolAllocator);
            swap(Slots, Other.Slots);
            swap(Occupied, Other.Occupied);
            swap(FreeSlots, Other.FreeSlots);
            swap(LiveSize, Other.LiveSize);
        }
        else {
            // @notice 非传播分配器且不相等时，交换为未定义行为；此处抛异常以消除 UB。
            if (PoolAllocator != Other.PoolAllocator)
                raiseLogicError("stable_sequence::swap: 分配器不相等且不传播");
            using std::swap;
            swap(Slots, Other.Slots);
            swap(Occupied, Other.Occupied);
            swap(FreeSlots, Other.FreeSlots);
            swap(LiveSize, Other.LiveSize);
        }
    }

    // @brief 返回迭代器对应的物理槽位下标（稳定，可作外部映射的紧凑句柄）。
    // @param Pos 指向某元素的迭代器
    // @return 该元素的物理槽位下标
    size_type getSlotIndex(const_iterator Pos) const {
        return Pos.Index;
    }

    // @brief 由物理槽位下标构造迭代器（用于按下标删除）。
    // @param Index 物理槽位下标
    // @return 指向该槽位的迭代器
    // @notice 越界或指向空闲槽位时抛 std::out_of_range。
    iterator getIterator(size_type Index) {
        if (Index >= Slots.size() || !isOccupied(Index))
            raiseOutOfRange("stable_sequence::getIterator: 无效槽位下标");
        return iterator(this, Index);
    }

private:
    // ------------------------------------------------------------------ //
    // 内部辅助。                                                          //
    // ------------------------------------------------------------------ //
    // @brief 占用标志读取（编译期分派：平凡类型读位图，非平凡类型读槽位内标志）。
    bool isOccupied(size_type Index) const {
        if constexpr (IsTrivialType) {
            return Occupied[Index];
        }
        else {
            return Slots[Index].IsOccupied;
        }
    }

    // @brief 占用标志写入（编译期分派）。
    void setOccupied(size_type Index, bool Value) {
        if constexpr (IsTrivialType) {
            Occupied[Index] = Value;
        }
        else {
            Slots[Index].IsOccupied = Value;
        }
    }

    // @brief 使占用位图大小与槽位存储对齐（平凡类型专用；非平凡类型为空操作）。
    void resizeOccupied() {
        if constexpr (IsTrivialType) {
            Occupied.resize(Slots.size(), false);
        }
    }

    template<typename InputIterator>
    void appendRange(InputIterator First, InputIterator Last) {
        for (; First != Last; ++First)
            emplaceBack(*First);
    }

    // @brief 在空闲槽位中构造元素，返回其物理下标。
    // @return 新元素所在的物理槽位下标
    template<typename... Args>
    size_type emplaceIntoFreeSlot(Args &&... Arguments) {
        size_type Index    = acquireFreeIndex();
        slot_type &SlotRef = Slots[Index];
        // @notice 构造抛异常时把槽位退回空闲链表(强异常保证);
        //         无异常构建下 fail_guard 为空操作.
        auto Rollback = fail_guard([this, Index] {
            markSlotFree(Index);
        });
        impl::constructInStorage(SlotRef.Storage,
                                 std::forward<Args>(Arguments)...);
        setOccupied(Index, true);
        ++LiveSize;
        return Index;
    }

    // @brief 不增长的单个刷入：从空闲链表取一个槽位并构造 Value。
    void fillOneElement(const_reference Value) {
        size_type Index    = acquireFreeIndexNoGrow();
        slot_type &SlotRef = Slots[Index];
        auto Rollback = fail_guard([this, Index] {
            markSlotFree(Index);
        });
        impl::constructInStorage(SlotRef.Storage, Value);
        setOccupied(Index, true);
        ++LiveSize;
    }

    // @brief 不增长的槽位获取：无空闲槽位时抛 std::length_error。
    size_type acquireFreeIndexNoGrow() {
        if (FreeSlots.empty())
            raiseLengthError("stable_sequence::fill: 空闲槽位不足");
        size_type Index = FreeSlots.back();
        FreeSlots.pop_back();
        return Index;
    }

    // @notice 若直接复用 LIFO 空闲链表，会反转迭代顺序。
    void copyElementsFrom(stable_sequence const &Other) {
        Slots.clear();
        FreeSlots.clear();
        resizeOccupied();
        LiveSize = 0;
        for (const_iterator It = Other.cbegin(); It != Other.cend(); ++It)
            emplaceBack(*It);
    }

    void copyAssignImpl(stable_sequence const &Other) {
        if constexpr (propagate_on_container_copy_assignment::value) {
            if (PoolAllocator != Other.PoolAllocator) {
                clear();
                Slots         = container_type(slot_allocator(Other.PoolAllocator));
                FreeSlots     = freelist_type(freelist_allocator(Other.PoolAllocator));
                PoolAllocator = Other.PoolAllocator;
                LiveSize      = 0;
                resizeOccupied();
            }
            copyElementsFrom(Other);
        }
        else {
            clear();
            copyElementsFrom(Other);
        }
    }

    void moveAssignImpl(stable_sequence &&Other) {
        if constexpr (propagate_on_container_move_assignment::value) {
            PoolAllocator  = std::move(Other.PoolAllocator);
            Slots          = std::move(Other.Slots);
            Occupied       = std::move(Other.Occupied);
            FreeSlots      = std::move(Other.FreeSlots);
            LiveSize       = Other.LiveSize;
            Other.LiveSize = 0;
        }
        else {
            if (PoolAllocator == Other.PoolAllocator) {
                Slots          = std::move(Other.Slots);
                Occupied       = std::move(Other.Occupied);
                FreeSlots      = std::move(Other.FreeSlots);
                LiveSize       = Other.LiveSize;
                Other.LiveSize = 0;
            }
            else {
                Slots.clear();
                FreeSlots.clear();
                resizeOccupied();
                LiveSize = 0;
                for (iterator It = Other.begin(); It != Other.end(); ++It)
                    emplaceBack(std::move(*It));
                Other.clear();
            }
        }
    }

    // @brief 取得一个空闲槽位下标；无空闲时增长一个槽位。
    size_type acquireFreeIndex() {
        if (!FreeSlots.empty()) {
            size_type Index = FreeSlots.back();
            FreeSlots.pop_back();
            return Index;
        }
        Slots.emplace_back();
        // @notice 占用位图增长失败时回滚新槽位(平凡类型须保持位图与槽位等长).
        auto Rollback = fail_guard([this] {
            Slots.pop_back();
        });
        resizeOccupied();
        return Slots.size() - 1;
    }

    // @brief 将槽位标记为空闲并放回空闲链表。
    void markSlotFree(size_type Index) {
        setOccupied(Index, false);
        FreeSlots.push_back(Index);
    }

    size_type findFirstOccupied() const {
        size_type Index = 0;
        while (Index < Slots.size() && !isOccupied(Index))
            ++Index;
        return Index;
    }

    size_type findLastOccupied() const {
        size_type Index = Slots.size();
        while (Index != 0 && !isOccupied(Index - 1))
            --Index;
        return Index - 1;
    }

    size_type findNextOccupied(size_type From) const {
        size_type Index = From + 1;
        while (Index < Slots.size() && !isOccupied(Index))
            ++Index;
        return Index;
    }

    size_type findNthOccupied(size_type Pos) const {
        size_type Index = 0;
        size_type Seen  = 0;
        while (Index < Slots.size()) {
            if (isOccupied(Index)) {
                if (Seen == Pos)
                    break;
                ++Seen;
            }
            ++Index;
        }
        return Index;
    }

    void checkIndex(size_type Pos) const {
        if (Pos >= LiveSize)
            raiseOutOfRange("stable_sequence: index out of range");
    }

    void checkNotEmpty() const {
        if (LiveSize == 0)
            raiseOutOfRange("stable_sequence: 空池");
    }

    void validateErase(const_iterator Pos) const {
        if (Pos.Owner != this || Pos.Index >= Slots.size() || !isOccupied(Pos.Index))
            raiseOutOfRange("stable_sequence::erase: 无效迭代器");
    }

    // @brief 校验区间迭代器同属本池且 First 不晚于 Last.
    void validateEraseRange(const_iterator First, const_iterator Last) const {
        if (First.Owner != this || Last.Owner != this ||
            First.Index > Last.Index || Last.Index > Slots.size())
            raiseOutOfRange("stable_sequence::erase: 无效迭代器区间");
    }

    static void callShrinkToFit(container_type &Cont) {
        if constexpr (impl::HasShrinkToFit<container_type>::value) {
            Cont.shrink_to_fit();
        }
    }

    // ------------------------------------------------------------------ //
    // 成员。                                                              //
    // ------------------------------------------------------------------ //
    [[no_unique_address]] Allocator PoolAllocator;
    container_type                  Slots;
    // @notice 占用位图：仅平凡可拷贝类型使用；非平凡类型为空（读取走槽位内标志）。
    std::vector<bool>               Occupied;
    freelist_type                    FreeSlots;
    size_type                       LiveSize;
};

// @brief 类外定义：iterator -> const_iterator 隐式转换。
template<typename Type, typename Allocator,
         template <typename, typename> class Container>
inline stable_sequence<Type, Allocator, Container>::const_iterator::const_iterator(
    stable_sequence<Type, Allocator, Container>::iterator const &Other)
    : Owner(Other.Owner)
  , Index(Other.Index) {
}

// @brief 类外定义：iterator 与 const_iterator 的交叉比较（委托给 const_iterator）。
template<typename Type, typename Allocator,
         template <typename, typename> class Container>
inline bool stable_sequence<Type, Allocator, Container>::iterator::operator==(
    typename stable_sequence<Type, Allocator, Container>::const_iterator const &Rhs) const {
    return Rhs == *this;
}

template<typename Type, typename Allocator,
         template <typename, typename> class Container>
inline bool stable_sequence<Type, Allocator, Container>::iterator::operator!=(
    typename stable_sequence<Type, Allocator, Container>::const_iterator const &Rhs) const {
    return !(Rhs == *this);
}

/**
 * @brief 偏特化：以 std::list 作为节点型底层存储，槽位以稳定的链表迭代器寻址。
 * @notice 节点型存储的槽位内 bool 相对节点指针开销可忽略，故不采用紧凑位图；
 *         其稳定句柄是链表迭代器（非下标）。
 */
template<typename Type, typename Allocator>
class stable_sequence<Type, Allocator, std::list> {
private:
    using slot_type      = impl::slot<Type>;
    using slot_allocator =
    typename std::allocator_traits<Allocator>::template rebind_alloc<slot_type>;

    using allocator_traits = std::allocator_traits<Allocator>;

public:
    using allocator_type  = Allocator;
    using value_type      = Type;
    using container_type  = std::list<slot_type, slot_allocator>;
    using size_type       = typename container_type::size_type;
    using difference_type = typename container_type::difference_type;
    using reference       = value_type &;
    using const_reference = value_type const &;
    using pointer         = value_type *;
    using const_pointer   = value_type const *;

    class const_iterator;
    class iterator;

    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

private:
    using SlotIterator      = typename container_type::iterator;
    using ConstSlotIterator = typename container_type::const_iterator;

    using freelist_allocator =
    typename allocator_traits::template rebind_alloc<SlotIterator>;
    using freelist_type = std::vector<SlotIterator, freelist_allocator>;

    using propagate_on_container_copy_assignment =
    typename allocator_traits::propagate_on_container_copy_assignment;
    using propagate_on_container_move_assignment =
    typename allocator_traits::propagate_on_container_move_assignment;
    using propagate_on_container_swap =
    typename allocator_traits::propagate_on_container_swap;
    using is_always_equal =
    typename allocator_traits::is_always_equal;

public:
    // @notice 两种迭代器都持有可变链表迭代器：const 语义由 Owner 指针保证，
    //         const_iterator 仅暴露只读访问。
    class iterator {
        friend class stable_sequence;
        friend class const_iterator;

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type        = stable_sequence::value_type;
        using difference_type   = stable_sequence::difference_type;
        using pointer           = stable_sequence::pointer;
        using reference         = stable_sequence::reference;

        iterator() : Owner(nullptr) {
        }

        reference operator*() const {
            return *impl::getObjectPointer(It->Storage);
        }

        pointer operator->() const {
            return impl::getObjectPointer(It->Storage);
        }

        iterator &operator++() {
            advanceToNextOccupied();
            return *this;
        }

        iterator operator++(i32) {
            iterator Temp(*this);
            ++*this;
            return Temp;
        }

        iterator &operator--() {
            retreatToPreviousOccupied();
            return *this;
        }

        iterator operator--(i32) {
            iterator Temp(*this);
            --*this;
            return Temp;
        }

        bool operator==(iterator const &Rhs) const {
            return Owner == Rhs.Owner && It == Rhs.It;
        }

        bool operator!=(iterator const &Rhs) const {
            return !(*this == Rhs);
        }

        bool operator==(const_iterator const &Rhs) const;

        bool operator!=(const_iterator const &Rhs) const;

    private:
        iterator(stable_sequence* InOwner, SlotIterator InIt)
            : Owner(InOwner)
          , It(InIt) {
        }

        void advanceToNextOccupied() {
            do {
                ++It;
            }
            while (It != Owner->Slots.end() && !It->IsOccupied);
        }

        void retreatToPreviousOccupied() {
            do {
                --It;
            }
            while (It != Owner->Slots.begin() && !It->IsOccupied);
        }

        stable_sequence*  Owner;
        SlotIterator It;
    };

    class const_iterator {
        friend class stable_sequence;
        friend class iterator;

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type        = stable_sequence::value_type;
        using difference_type   = stable_sequence::difference_type;
        using pointer           = stable_sequence::const_pointer;
        using reference         = stable_sequence::const_reference;

        const_iterator() : Owner(nullptr) {
        }

        const_iterator(iterator const &Other);

        reference operator*() const {
            return *impl::getObjectPointer(It->Storage);
        }

        pointer operator->() const {
            return impl::getObjectPointer(It->Storage);
        }

        const_iterator &operator++() {
            advanceToNextOccupied();
            return *this;
        }

        const_iterator operator++(i32) {
            const_iterator Temp(*this);
            ++*this;
            return Temp;
        }

        const_iterator &operator--() {
            retreatToPreviousOccupied();
            return *this;
        }

        const_iterator operator--(i32) {
            const_iterator Temp(*this);
            --*this;
            return Temp;
        }

        bool operator==(const_iterator const &Rhs) const {
            return Owner == Rhs.Owner && It == Rhs.It;
        }

        bool operator!=(const_iterator const &Rhs) const {
            return !(*this == Rhs);
        }

        bool operator==(iterator const &Rhs) const {
            return Owner == Rhs.Owner && It == Rhs.It;
        }

        bool operator!=(iterator const &Rhs) const {
            return !(*this == Rhs);
        }

    private:
        const_iterator(stable_sequence const* InOwner, SlotIterator InIt)
            : Owner(InOwner)
          , It(InIt) {
        }

        void advanceToNextOccupied() {
            do {
                ++It;
            }
            while (It != Owner->Slots.end() && !It->IsOccupied);
        }

        void retreatToPreviousOccupied() {
            do {
                --It;
            }
            while (It != Owner->Slots.begin() && !It->IsOccupied);
        }

        stable_sequence const* Owner;
        SlotIterator      It;
    };

public:
    stable_sequence()
        : PoolAllocator(Allocator())
      , Slots(slot_allocator(PoolAllocator))
      , FreeSlots(freelist_allocator(PoolAllocator))
      , LiveSize(0) {
    }

    explicit stable_sequence(Allocator const &Alloc)
        : PoolAllocator(Alloc)
      , Slots(slot_allocator(PoolAllocator))
      , FreeSlots(freelist_allocator(PoolAllocator))
      , LiveSize(0) {
    }

    explicit stable_sequence(size_type Count)
        : stable_sequence(Allocator()) {
        for (size_type I = 0; I < Count; ++I)
            emplaceBack();
    }

    stable_sequence(size_type Count, const_reference Value)
        : stable_sequence(Allocator()) {
        for (size_type I = 0; I < Count; ++I)
            emplaceBack(Value);
    }

    stable_sequence(size_type Count, const_reference Value, Allocator const &Alloc)
        : stable_sequence(Alloc) {
        for (size_type I = 0; I < Count; ++I)
            emplaceBack(Value);
    }

    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    stable_sequence(InputIterator First, InputIterator Last)
        : stable_sequence(Allocator()) {
        appendRange(First, Last);
    }

    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    stable_sequence(InputIterator First, InputIterator Last, Allocator const &Alloc)
        : stable_sequence(Alloc) {
        appendRange(First, Last);
    }

    stable_sequence(std::initializer_list<value_type> Init)
        : stable_sequence(Allocator()) {
        appendRange(Init.begin(), Init.end());
    }

    stable_sequence(std::initializer_list<value_type> Init, Allocator const &Alloc)
        : stable_sequence(Alloc) {
        appendRange(Init.begin(), Init.end());
    }

    stable_sequence(stable_sequence const &Other)
        : PoolAllocator(allocator_traits::select_on_container_copy_construction(
                                                                          Other.PoolAllocator))
      , Slots(slot_allocator(PoolAllocator))
      , FreeSlots(freelist_allocator(PoolAllocator))
      , LiveSize(0) {
        copyElementsFrom(Other);
    }

    stable_sequence(stable_sequence &&Other)
        noexcept(std::is_nothrow_move_constructible_v<Allocator>)
        : PoolAllocator(std::move(Other.PoolAllocator))
      , Slots(std::move(Other.Slots))
      , FreeSlots(std::move(Other.FreeSlots))
      , LiveSize(Other.LiveSize) {
        Other.LiveSize = 0;
    }

    ~stable_sequence() = default;

    stable_sequence &operator=(stable_sequence const &Other) {
        if (this != &Other)
            copyAssignImpl(Other);
        return *this;
    }

    stable_sequence &operator=(stable_sequence &&Other)
        noexcept(propagate_on_container_move_assignment::value ||
                 is_always_equal::value) {
        moveAssignImpl(std::move(Other));
        return *this;
    }

    stable_sequence &operator=(std::initializer_list<value_type> Init) {
        assign(Init);
        return *this;
    }

    allocator_type get_allocator() const {
        return PoolAllocator;
    }

    reference front() {
        checkNotEmpty();
        return *impl::getObjectPointer(findFirstOccupied()->Storage);
    }

    const_reference front() const {
        checkNotEmpty();
        return *impl::getObjectPointer(findFirstOccupied()->Storage);
    }

    reference back() {
        checkNotEmpty();
        return *impl::getObjectPointer(findLastOccupied()->Storage);
    }

    const_reference back() const {
        checkNotEmpty();
        return *impl::getObjectPointer(findLastOccupied()->Storage);
    }

    iterator begin() {
        return iterator(this, findFirstOccupied());
    }

    const_iterator begin() const {
        return const_iterator(this, findFirstOccupied());
    }

    const_iterator cbegin() const {
        return const_iterator(this, findFirstOccupied());
    }

    iterator end() {
        return iterator(this, endSlot());
    }

    const_iterator end() const {
        return const_iterator(this, endSlot());
    }

    const_iterator cend() const {
        return const_iterator(this, endSlot());
    }

    reverse_iterator rbegin() {
        return reverse_iterator(end());
    }

    const_reverse_iterator rbegin() const {
        return const_reverse_iterator(end());
    }

    const_reverse_iterator crbegin() const {
        return const_reverse_iterator(cend());
    }

    reverse_iterator rend() {
        return reverse_iterator(begin());
    }

    const_reverse_iterator rend() const {
        return const_reverse_iterator(begin());
    }

    const_reverse_iterator crend() const {
        return const_reverse_iterator(cbegin());
    }

    [[nodiscard]] bool empty() const {
        return LiveSize == 0;
    }

    size_type size() const {
        return LiveSize;
    }

    size_type max_size() const {
        return std::min(Slots.max_size(), FreeSlots.max_size());
    }

    size_type capacity() const {
        return Slots.size();
    }

    size_type getFreeCount() const {
        return Slots.size() - LiveSize;
    }

    void reserve(size_type NewCapacity) {
        size_type OldSize     = Slots.size();
        size_type OldFreeSize = FreeSlots.size();
        // @notice 增长中途抛异常时回滚新增节点与空闲链表(基本保证).
        auto Rollback = fail_guard([this, OldSize, OldFreeSize] {
            while (FreeSlots.size() > OldFreeSize) {
                FreeSlots.pop_back();
            }
            while (Slots.size() > OldSize) {
                Slots.pop_back();
            }
        });
        std::vector<SlotIterator> NewSlots;
        while (Slots.size() < NewCapacity) {
            Slots.emplace_back();
            NewSlots.push_back(std::prev(Slots.end()));
        }
        // @notice 新增节点逆序入栈，使 LIFO 弹出为正向。
        for (typename std::vector<SlotIterator>::const_reverse_iterator It =
                 NewSlots.rbegin();
             It != NewSlots.rend(); ++It)
            FreeSlots.push_back(*It);
    }

    // @brief 删除所有空闲节点，将其内存归还分配器。
    void shrink() {
        for (typename freelist_type::const_iterator It = FreeSlots.begin();
             It != FreeSlots.end(); ++It)
            Slots.erase(*It);
        FreeSlots.clear();
    }

    void clear() {
        for (SlotIterator It = Slots.begin(); It != Slots.end(); ++It) {
            if (It->IsOccupied) {
                impl::destroyInStorage(It->Storage);
                It->IsOccupied = false;
            }
        }
        LiveSize = 0;
        FreeSlots.clear();
        FreeSlots.reserve(Slots.size());
        for (SlotIterator It = Slots.begin(); It != Slots.end(); ++It)
            FreeSlots.push_back(It);
        // @notice 逆序，使后续 fill/append 为正向（节点顺序）。
        std::reverse(FreeSlots.begin(), FreeSlots.end());
    }

    void push(const_reference Value) {
        emplaceBack(Value);
    }

    void push(value_type &&Value) {
        emplaceBack(std::move(Value));
    }

    template<typename... Args>
    reference emplaceBack(Args &&... Arguments) {
        return *impl::getObjectPointer(
                                                   emplaceIntoFreeSlot(std::forward<Args>(Arguments)...)->Storage);
    }

    // @brief 追加元素并返回指向它的迭代器（节点型存储中迭代器稳定）。
    iterator append(const_reference Value) {
        return iterator(this, emplaceIntoFreeSlot(Value));
    }

    iterator append(value_type &&Value) {
        return iterator(this, emplaceIntoFreeSlot(std::move(Value)));
    }

    void popBack() {
        checkNotEmpty();
        erase(const_iterator(this, findLastOccupied()));
    }

    // @notice 无效迭代器（end()、空闲槽位、其它池）抛 std::out_of_range。
    iterator erase(const_iterator Pos) {
        validateErase(Pos);
        SlotIterator It = Pos.It;
        impl::destroyInStorage(It->Storage);
        It->IsOccupied = false;
        FreeSlots.push_back(It);
        --LiveSize;
        return iterator(this, findNextOccupied(It));
    }

    iterator erase(const_iterator First, const_iterator Last) {
        validateEraseRange(First, Last);
        SlotIterator It   = First.It;
        SlotIterator Stop = Last.It;
        while (It != Stop) {
            SlotIterator Next = It;
            ++Next;
            if (It->IsOccupied) {
                impl::destroyInStorage(It->Storage);
                It->IsOccupied = false;
                FreeSlots.push_back(It);
                --LiveSize;
            }
            It = Next;
        }
        return iterator(this, Stop);
    }

    void resize(size_type Count) {
        while (LiveSize < Count)
            emplaceBack();
        while (LiveSize > Count)
            popBack();
    }

    void resize(size_type Count, const_reference Value) {
        while (LiveSize < Count)
            emplaceBack(Value);
        while (LiveSize > Count)
            popBack();
    }

    void assign(size_type Count, const_reference Value) {
        Slots.clear();
        FreeSlots.clear();
        LiveSize = 0;
        for (size_type I = 0; I < Count; ++I)
            emplaceBack(Value);
    }

    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    void assign(InputIterator First, InputIterator Last) {
        Slots.clear();
        FreeSlots.clear();
        LiveSize = 0;
        appendRange(First, Last);
    }

    void assign(std::initializer_list<value_type> Init) {
        assign(Init.begin(), Init.end());
    }

    // @brief 从区间 [First, Last) 批量刷入元素，复用空闲槽位（不触发池内存分配）。
    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    size_type fill(InputIterator First, InputIterator Last) {
        size_type Count = 0;
        for (; First != Last; ++First) {
            fillOneElement(*First);
            ++Count;
        }
        return Count;
    }

    // @brief 批量刷入 Count 个 Value 副本（不触发池内存分配）。
    size_type fill(size_type Count, const_reference Value) {
        for (size_type I = 0; I < Count; ++I)
            fillOneElement(Value);
        return Count;
    }

    // @brief 交换内容（分配器仅在 propagate_on_container_swap 为真时交换）。
    void swap(stable_sequence &Other) {
        if constexpr (propagate_on_container_swap::value) {
            using std::swap;
            swap(PoolAllocator, Other.PoolAllocator);
            swap(Slots, Other.Slots);
            swap(FreeSlots, Other.FreeSlots);
            swap(LiveSize, Other.LiveSize);
        }
        else {
            // @notice 非传播分配器且不相等时，交换为未定义行为；此处抛异常以消除 UB。
            if (PoolAllocator != Other.PoolAllocator)
                raiseLogicError("stable_sequence::swap: 分配器不相等且不传播");
            using std::swap;
            swap(Slots, Other.Slots);
            swap(FreeSlots, Other.FreeSlots);
            swap(LiveSize, Other.LiveSize);
        }
    }

private:
    template<typename InputIterator>
    void appendRange(InputIterator First, InputIterator Last) {
        for (; First != Last; ++First)
            emplaceBack(*First);
    }

    // @brief 在空闲节点中构造元素，返回其内部链表迭代器。
    template<typename... Args>
    SlotIterator emplaceIntoFreeSlot(Args &&... Arguments) {
        SlotIterator It      = acquireFreeSlot();
        slot_type &   SlotRef = *It;
        auto Rollback = fail_guard([this, It] {
            markSlotFree(It);
        });
        impl::constructInStorage(SlotRef.Storage,
                                 std::forward<Args>(Arguments)...);
        SlotRef.IsOccupied = true;
        ++LiveSize;
        return It;
    }

    // @brief 不增长的单个刷入：从空闲链表取一个节点并构造 Value。
    void fillOneElement(const_reference Value) {
        SlotIterator It      = acquireFreeSlotNoGrow();
        slot_type &   SlotRef = *It;
        auto Rollback = fail_guard([this, It] {
            markSlotFree(It);
        });
        impl::constructInStorage(SlotRef.Storage, Value);
        SlotRef.IsOccupied = true;
        ++LiveSize;
    }

    // @brief 不增长的节点获取：无空闲节点时抛 std::length_error。
    SlotIterator acquireFreeSlotNoGrow() {
        if (FreeSlots.empty())
            raiseLengthError("stable_sequence::fill: 空闲槽位不足");
        SlotIterator It = FreeSlots.back();
        FreeSlots.pop_back();
        return It;
    }

    void copyElementsFrom(stable_sequence const &Other) {
        // @notice 若直接复用 LIFO 空闲链表，会反转迭代顺序。
        Slots.clear();
        FreeSlots.clear();
        LiveSize = 0;
        for (const_iterator It = Other.cbegin(); It != Other.cend(); ++It)
            emplaceBack(*It);
    }

    void copyAssignImpl(stable_sequence const &Other) {
        if constexpr (propagate_on_container_copy_assignment::value) {
            if (PoolAllocator != Other.PoolAllocator) {
                clear();
                Slots         = container_type(slot_allocator(Other.PoolAllocator));
                FreeSlots     = freelist_type(freelist_allocator(Other.PoolAllocator));
                PoolAllocator = Other.PoolAllocator;
                LiveSize      = 0;
            }
            copyElementsFrom(Other);
        }
        else {
            clear();
            copyElementsFrom(Other);
        }
    }

    void moveAssignImpl(stable_sequence &&Other) {
        if constexpr (propagate_on_container_move_assignment::value) {
            PoolAllocator  = std::move(Other.PoolAllocator);
            Slots          = std::move(Other.Slots);
            FreeSlots      = std::move(Other.FreeSlots);
            LiveSize       = Other.LiveSize;
            Other.LiveSize = 0;
        }
        else {
            if (PoolAllocator == Other.PoolAllocator) {
                Slots          = std::move(Other.Slots);
                FreeSlots      = std::move(Other.FreeSlots);
                LiveSize       = Other.LiveSize;
                Other.LiveSize = 0;
            }
            else {
                Slots.clear();
                FreeSlots.clear();
                LiveSize = 0;
                for (iterator It = Other.begin(); It != Other.end(); ++It) {
                    emplaceBack(std::move(*It));
                }
                Other.clear();
            }
        }
    }

    // @brief 取得一个空闲槽位；无空闲时新增一个节点。
    SlotIterator acquireFreeSlot() {
        if (!FreeSlots.empty()) {
            SlotIterator It = FreeSlots.back();
            FreeSlots.pop_back();
            return It;
        }
        Slots.emplace_back();
        return std::prev(Slots.end());
    }

    void markSlotFree(SlotIterator It) {
        It->IsOccupied = false;
        FreeSlots.push_back(It);
    }

    void checkNotEmpty() const {
        if (LiveSize == 0)
            raiseOutOfRange("stable_sequence: 空池");
    }

    void validateErase(const_iterator Pos) const {
        if (Pos.Owner != this || Pos.It == endSlot() || !Pos.It->IsOccupied)
            raiseOutOfRange("stable_sequence::erase: 无效迭代器");
    }

    // @brief 校验区间迭代器同属本池且 First 不晚于 Last(O(区间), 与删除同阶).
    void validateEraseRange(const_iterator First, const_iterator Last) const {
        if (First.Owner != this || Last.Owner != this)
            raiseOutOfRange("stable_sequence::erase: 无效迭代器区间");
        for (SlotIterator It = First.It;; ++It) {
            if (It == Last.It)
                return;
            if (It == endSlot())
                raiseOutOfRange("stable_sequence::erase: 无效迭代器区间");
        }
    }

    // @notice 下面的 const 成员仅为了取得可变迭代器而对底层容器做 const_cast；
    //         节点始终由本池以非 const 持有，因此这是安全的，且此处无任何修改。
    SlotIterator endSlot() const {
        return const_cast<container_type &>(Slots).end();
    }

    SlotIterator findFirstOccupied() const {
        container_type &MutableSlots = const_cast<container_type &>(Slots);
        for (SlotIterator It = MutableSlots.begin(); It != MutableSlots.end(); ++It) {
            if (It->IsOccupied) {
                return It;
            }
        }
        return MutableSlots.end();
    }

    SlotIterator findLastOccupied() const {
        container_type &MutableSlots = const_cast<container_type &>(Slots);
        SlotIterator    It           = MutableSlots.end();
        while (It != MutableSlots.begin()) {
            --It;
            if (It->IsOccupied) {
                return It;
            }
        }
        return MutableSlots.end();
    }

    SlotIterator findNextOccupied(SlotIterator From) const {
        SlotIterator End = endSlot();
        do {
            ++From;
        }
        while (From != End && !From->IsOccupied);
        return From;
    }

    [[no_unique_address]] Allocator PoolAllocator;
    container_type                  Slots;
    freelist_type                    FreeSlots;
    size_type                       LiveSize;
};

// @brief 类外定义：iterator -> const_iterator 隐式转换。
template<typename Type, typename Allocator>
inline stable_sequence<Type, Allocator, std::list>::const_iterator::const_iterator(
    stable_sequence<Type, Allocator, std::list>::iterator const &Other)
    : Owner(Other.Owner)
    , It(Other.It) {
}

// @brief 类外定义：iterator 与 const_iterator 的交叉比较（委托给 const_iterator）。
template<typename Type, typename Allocator>
inline bool stable_sequence<Type, Allocator, std::list>::iterator::operator==(
    typename stable_sequence<Type, Allocator, std::list>::const_iterator const &Rhs) const {
    return Rhs == *this;
}

template<typename Type, typename Allocator>
inline bool stable_sequence<Type, Allocator, std::list>::iterator::operator!=(
    typename stable_sequence<Type, Allocator, std::list>::const_iterator const &Rhs) const {
    return !(Rhs == *this);
}

/**
 * @brief 定容对象池：以 std::array 作为底层存储，容量编译期固定、不支持增长。
 * @notice 适用于容量上界已知、需避免动态分配的场景。满时 emplaceBack/push/append
 *         抛出 std::length_error。占用标志：平凡类型用 std::bitset 位图，
 *         非平凡类型用槽位内 bool。不提供 reserve/shrink/resize/assign。
 */
template<typename Type, std::size_t Capacity>
class fixed_object_pool {
private:
    using slot_type                      = typename impl::slot_selector<Type>::type;
    static constexpr bool IsTrivialType = std::is_trivially_copyable_v<Type>;

public:
    using value_type      = Type;
    using size_type       = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference       = value_type &;
    using const_reference = value_type const &;
    using pointer         = value_type *;
    using const_pointer   = value_type const *;

    class const_iterator;
    class iterator;

    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

public:
    // @brief 可变元素的双向迭代器。
    class iterator {
        friend class fixed_object_pool;
        friend class const_iterator;

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type        = fixed_object_pool::value_type;
        using difference_type   = fixed_object_pool::difference_type;
        using pointer           = fixed_object_pool::pointer;
        using reference         = fixed_object_pool::reference;

        iterator() : Owner(nullptr)
                 , Index(0) {
        }

        reference operator*() const {
            return *impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        pointer operator->() const {
            return impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        iterator &operator++() {
            advanceToNextOccupied();
            return *this;
        }

        iterator operator++(i32) {
            iterator Temp(*this);
            ++*this;
            return Temp;
        }

        iterator &operator--() {
            retreatToPreviousOccupied();
            return *this;
        }

        iterator operator--(i32) {
            iterator Temp(*this);
            --*this;
            return Temp;
        }

        bool operator==(iterator const &Rhs) const {
            return Owner == Rhs.Owner && Index == Rhs.Index;
        }

        bool operator!=(iterator const &Rhs) const {
            return !(*this == Rhs);
        }

        bool operator==(const_iterator const &Rhs) const;

        bool operator!=(const_iterator const &Rhs) const;

    private:
        iterator(fixed_object_pool* InOwner, size_type InIndex)
            : Owner(InOwner)
          , Index(InIndex) {
        }

        void advanceToNextOccupied() {
            do {
                ++Index;
            }
            while (Index < Capacity && !Owner->isOccupied(Index));
        }

        void retreatToPreviousOccupied() {
            do {
                --Index;
            }
            while (Index != static_cast<size_type>(-1) &&
                   !Owner->isOccupied(Index));
        }

        fixed_object_pool* Owner;
        size_type        Index;
    };

    // @brief 只读元素的双向迭代器。
    class const_iterator {
        friend class fixed_object_pool;
        friend class iterator;

    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type        = fixed_object_pool::value_type;
        using difference_type   = fixed_object_pool::difference_type;
        using pointer           = fixed_object_pool::const_pointer;
        using reference         = fixed_object_pool::const_reference;

        const_iterator() : Owner(nullptr)
                       , Index(0) {
        }

        const_iterator(iterator const &Other);

        reference operator*() const {
            return *impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        pointer operator->() const {
            return impl::getObjectPointer(Owner->Slots[Index].Storage);
        }

        const_iterator &operator++() {
            advanceToNextOccupied();
            return *this;
        }

        const_iterator operator++(i32) {
            const_iterator Temp(*this);
            ++*this;
            return Temp;
        }

        const_iterator &operator--() {
            retreatToPreviousOccupied();
            return *this;
        }

        const_iterator operator--(i32) {
            const_iterator Temp(*this);
            --*this;
            return Temp;
        }

        bool operator==(const_iterator const &Rhs) const {
            return Owner == Rhs.Owner && Index == Rhs.Index;
        }

        bool operator!=(const_iterator const &Rhs) const {
            return !(*this == Rhs);
        }

        bool operator==(iterator const &Rhs) const {
            return Owner == Rhs.Owner && Index == Rhs.Index;
        }

        bool operator!=(iterator const &Rhs) const {
            return !(*this == Rhs);
        }

    private:
        const_iterator(fixed_object_pool const* InOwner, size_type InIndex)
            : Owner(InOwner)
          , Index(InIndex) {
        }

        void advanceToNextOccupied() {
            do {
                ++Index;
            }
            while (Index < Capacity && !Owner->isOccupied(Index));
        }

        void retreatToPreviousOccupied() {
            do {
                --Index;
            }
            while (Index != static_cast<size_type>(-1) &&
                   !Owner->isOccupied(Index));
        }

        fixed_object_pool const* Owner;
        size_type              Index;
    };

public:
    // @brief 默认构造：所有槽位初始为空闲。
    fixed_object_pool()
        : Slots()
      , Occupied()
      , FreeSlots()
      , FreeCount(0)
      , LiveSize(0) {
        // @notice 逆序填充，使 LIFO 弹出顺序为 0,1,2,...,Capacity-1（正向插入）。
        for (size_type I = 0; I < Capacity; ++I)
            FreeSlots[I] = Capacity - 1 - I;
        FreeCount = Capacity;
    }

    // @notice slot 的移动为标准（非破坏性）语义，因此默认移动后源对象内部
    //         保持一致（槽位占用状态与 LiveSize/FreeCount 相符）。
    fixed_object_pool(fixed_object_pool const &) = default;

    fixed_object_pool(fixed_object_pool &&) = default;

    fixed_object_pool &operator=(fixed_object_pool const &) = default;

    fixed_object_pool &operator=(fixed_object_pool &&) = default;

    // @brief 带边界检查的元素访问，越界抛 std::out_of_range。
    reference at(size_type Pos) {
        return (*this)[Pos];
    }

    const_reference at(size_type Pos) const {
        return (*this)[Pos];
    }

    // @brief 元素访问（第 Pos 个有效元素）；越界抛 std::out_of_range。
    // @notice 本 operator[] 做边界检查，避免越界 UB。
    reference operator[](size_type Pos) {
        return const_cast<reference>(
            static_cast<fixed_object_pool const &>(*this)[Pos]);
    }

    const_reference operator[](size_type Pos) const {
        checkIndex(Pos);
        return *impl::getObjectPointer(
                                                   Slots[findNthOccupied(Pos)].Storage);
    }

    reference front() {
        checkNotEmpty();
        return *impl::getObjectPointer(
                                                   Slots[findFirstOccupied()].Storage);
    }

    const_reference front() const {
        checkNotEmpty();
        return *impl::getObjectPointer(
                                                   Slots[findFirstOccupied()].Storage);
    }

    reference back() {
        checkNotEmpty();
        return *impl::getObjectPointer(
                                                   Slots[findLastOccupied()].Storage);
    }

    const_reference back() const {
        checkNotEmpty();
        return *impl::getObjectPointer(
                                                   Slots[findLastOccupied()].Storage);
    }

    iterator begin() {
        return iterator(this, findFirstOccupied());
    }

    const_iterator begin() const {
        return const_iterator(this, findFirstOccupied());
    }

    const_iterator cbegin() const {
        return const_iterator(this, findFirstOccupied());
    }

    iterator end() {
        return iterator(this, Capacity);
    }

    const_iterator end() const {
        return const_iterator(this, Capacity);
    }

    const_iterator cend() const {
        return const_iterator(this, Capacity);
    }

    reverse_iterator rbegin() {
        return reverse_iterator(end());
    }

    const_reverse_iterator rbegin() const {
        return const_reverse_iterator(end());
    }

    const_reverse_iterator crbegin() const {
        return const_reverse_iterator(cend());
    }

    reverse_iterator rend() {
        return reverse_iterator(begin());
    }

    const_reverse_iterator rend() const {
        return const_reverse_iterator(begin());
    }

    const_reverse_iterator crend() const {
        return const_reverse_iterator(cbegin());
    }

    bool empty() const {
        return LiveSize == 0;
    }

    size_type size() const {
        return LiveSize;
    }

    size_type capacity() const {
        return Capacity;
    }

    size_type getFreeCount() const {
        return Capacity - LiveSize;
    }

    bool isFull() const {
        return LiveSize == Capacity;
    }

    // @brief 清空所有元素（容量不变）。
    void clear() {
        for (size_type I = 0; I < Capacity; ++I) {
            if (isOccupied(I)) {
                impl::destroyInStorage(Slots[I].Storage);
                setOccupied(I, false);
            }
        }
        LiveSize = 0;
        for (size_type I = 0; I < Capacity; ++I)
            FreeSlots[I] = Capacity - 1 - I;
        FreeCount = Capacity;
    }

    void push(const_reference Value) {
        emplaceBack(Value);
    }

    void push(value_type &&Value) {
        emplaceBack(std::move(Value));
    }

    // @brief 原地构造新元素；满时抛 std::length_error。
    // @return 新元素的引用
    template<typename... Args>
    reference emplaceBack(Args &&... Arguments) {
        return *impl::getObjectPointer(
                                                   Slots[emplaceIntoFreeSlot(std::forward<Args>(Arguments)...)].Storage);
    }

    // @brief 追加元素并返回指向它的迭代器；满时抛 std::length_error。
    iterator append(const_reference Value) {
        return iterator(this, emplaceIntoFreeSlot(Value));
    }

    iterator append(value_type &&Value) {
        return iterator(this, emplaceIntoFreeSlot(std::move(Value)));
    }

    // @brief 从区间 [First, Last) 批量刷入元素，复用空闲槽位（不触发分配）。
    template<typename InputIterator>
        requires (!std::is_integral_v<InputIterator>)
    size_type fill(InputIterator First, InputIterator Last) {
        size_type Count = 0;
        for (; First != Last; ++First) {
            fillOneElement(*First);
            ++Count;
        }
        return Count;
    }

    // @brief 批量刷入 Count 个 Value 副本（不触发分配）。
    size_type fill(size_type Count, const_reference Value) {
        for (size_type I = 0; I < Count; ++I)
            fillOneElement(Value);
        return Count;
    }

    void popBack() {
        checkNotEmpty();
        erase(const_iterator(this, findLastOccupied()));
    }

    // @brief 删除单个元素（墓碑式，O(1)，不搬移）。
    // @notice 无效迭代器（end()、空闲槽位、其它池）抛 std::out_of_range。
    iterator erase(const_iterator Pos) {
        validateErase(Pos);
        size_type Index = Pos.Index;
        impl::destroyInStorage(Slots[Index].Storage);
        setOccupied(Index, false);
        FreeSlots[FreeCount++] = Index;
        --LiveSize;
        return iterator(this, findNextOccupied(Index));
    }

    // @brief 删除区间 [First, Last)（O(区间)，不搬移）。
    iterator erase(const_iterator First, const_iterator Last) {
        validateEraseRange(First, Last);
        size_type Stop = Last.Index;
        for (size_type Index = First.Index; Index < Stop; ++Index) {
            if (isOccupied(Index)) {
                impl::destroyInStorage(Slots[Index].Storage);
                setOccupied(Index, false);
                FreeSlots[FreeCount++] = Index;
                --LiveSize;
            }
        }
        return iterator(this, Stop);
    }

    void swap(fixed_object_pool &Other) {
        using std::swap;
        swap(Slots, Other.Slots);
        swap(Occupied, Other.Occupied);
        swap(FreeSlots, Other.FreeSlots);
        swap(FreeCount, Other.FreeCount);
        swap(LiveSize, Other.LiveSize);
    }

    // @brief 返回迭代器对应的物理槽位下标（稳定句柄）。
    size_type getSlotIndex(const_iterator Pos) const {
        return Pos.Index;
    }

    // @brief 由物理槽位下标构造迭代器。
    // @notice 越界或指向空闲槽位时抛 std::out_of_range。
    iterator getIterator(size_type Index) {
        if (Index >= Capacity || !isOccupied(Index))
            raiseOutOfRange("fixed_object_pool::getIterator: 无效槽位下标");
        return iterator(this, Index);
    }

private:
    bool isOccupied(size_type Index) const {
        if constexpr (IsTrivialType) {
            return Occupied[Index];
        }
        else {
            return Slots[Index].IsOccupied;
        }
    }

    void setOccupied(size_type Index, bool Value) {
        if constexpr (IsTrivialType) {
            Occupied[Index] = Value;
        }
        else {
            Slots[Index].IsOccupied = Value;
        }
    }

    // @brief 取得一个空闲槽位下标；满时抛 std::length_error。
    size_type acquireFreeIndex() {
        if (FreeCount == 0)
            raiseLengthError("fixed_object_pool: 已满，无空闲槽位");
        return FreeSlots[--FreeCount];
    }

    template<typename... Args>
    size_type emplaceIntoFreeSlot(Args &&... Arguments) {
        size_type Index    = acquireFreeIndex();
        slot_type &SlotRef = Slots[Index];
        auto Rollback = fail_guard([this, Index] {
            FreeSlots[FreeCount++] = Index;
        });
        impl::constructInStorage(SlotRef.Storage,
                                 std::forward<Args>(Arguments)...);
        setOccupied(Index, true);
        ++LiveSize;
        return Index;
    }

    // @brief 不增长的单个刷入：复用现有空闲槽位构造 Value（满时抛 length_error）。
    void fillOneElement(const_reference Value) {
        size_type Index    = acquireFreeIndex();
        slot_type &SlotRef = Slots[Index];
        auto Rollback = fail_guard([this, Index] {
            FreeSlots[FreeCount++] = Index;
        });
        impl::constructInStorage(SlotRef.Storage, Value);
        setOccupied(Index, true);
        ++LiveSize;
    }

    size_type findFirstOccupied() const {
        size_type Index = 0;
        while (Index < Capacity && !isOccupied(Index))
            ++Index;
        return Index;
    }

    size_type findLastOccupied() const {
        size_type Index = Capacity;
        while (Index != 0 && !isOccupied(Index - 1))
            --Index;
        return Index - 1;
    }

    size_type findNextOccupied(size_type From) const {
        size_type Index = From + 1;
        while (Index < Capacity && !isOccupied(Index))
            ++Index;
        return Index;
    }

    size_type findNthOccupied(size_type Pos) const {
        size_type Index = 0;
        size_type Seen  = 0;
        while (Index < Capacity) {
            if (isOccupied(Index)) {
                if (Seen == Pos)
                    break;
                ++Seen;
            }
            ++Index;
        }
        return Index;
    }

    void checkIndex(size_type Pos) const {
        if (Pos >= LiveSize)
            raiseOutOfRange("fixed_object_pool: index out of range");
    }

    void checkNotEmpty() const {
        if (LiveSize == 0)
            raiseOutOfRange("fixed_object_pool: 空池");
    }

    void validateErase(const_iterator Pos) const {
        if (Pos.Owner != this || Pos.Index >= Capacity || !isOccupied(Pos.Index))
            raiseOutOfRange("fixed_object_pool::erase: 无效迭代器");
    }

    // @brief 校验区间迭代器同属本池且 First 不晚于 Last.
    void validateEraseRange(const_iterator First, const_iterator Last) const {
        if (First.Owner != this || Last.Owner != this ||
            First.Index > Last.Index || Last.Index > Capacity)
            raiseOutOfRange("fixed_object_pool::erase: 无效迭代器区间");
    }

    std::array<slot_type, Capacity>  Slots;
    std::bitset<Capacity>           Occupied; // @notice 仅平凡类型使用；非平凡类型读槽位内标志。
    std::array<size_type, Capacity> FreeSlots;
    size_type                       FreeCount;
    size_type                       LiveSize;
};

// @brief 类外定义：iterator -> const_iterator 隐式转换。
template<typename Type, std::size_t Capacity>
inline fixed_object_pool<Type, Capacity>::const_iterator::const_iterator(
    fixed_object_pool<Type, Capacity>::iterator const &Other)
    : Owner(Other.Owner)
  , Index(Other.Index) {
}

// @brief 类外定义：iterator 与 const_iterator 的交叉比较（委托给 const_iterator）。
template<typename Type, std::size_t Capacity>
inline bool fixed_object_pool<Type, Capacity>::iterator::operator==(
    typename fixed_object_pool<Type, Capacity>::const_iterator const &Rhs) const {
    return Rhs == *this;
}

template<typename Type, std::size_t Capacity>
inline bool fixed_object_pool<Type, Capacity>::iterator::operator!=(
    typename fixed_object_pool<Type, Capacity>::const_iterator const &Rhs) const {
    return !(Rhs == *this);
}

// @brief fixed_object_pool 相等比较（对有效元素按字典序）。
template<typename Type, std::size_t Capacity>
bool operator==(fixed_object_pool<Type, Capacity> const &Lhs,
                fixed_object_pool<Type, Capacity> const &Rhs) {
    if (Lhs.size() != Rhs.size())
        return false;
    return std::equal(Lhs.begin(), Lhs.end(), Rhs.begin());
}

template<typename Type, std::size_t Capacity>
bool operator!=(fixed_object_pool<Type, Capacity> const &Lhs,
                fixed_object_pool<Type, Capacity> const &Rhs) {
    return !(Lhs == Rhs);
}

/**
 * @brief 线程安全对象池（互斥锁保护；非无锁）。
 * @notice 提供 acquire/release 语义（无迭代器），定容、句柄稳定。
 *         真正无锁版本（Treiber 栈 + ABA 规避）作为更高级的后续可选。
 */
template<typename Type, std::size_t Capacity>
class concurrent_object_pool {
public:
    using value_type = Type;
    using size_type  = std::size_t;
    using pointer    = Type *;

    // @brief 满时 emplace 返回的哨兵值。
    static constexpr size_type NoSlot = Capacity;

private:
    mutable std::mutex              Mutex;
    fixed_object_pool<Type, Capacity> Pool;

public:
    concurrent_object_pool() = default;

    // @brief 线程安全地构造并取得一个对象，返回其稳定槽位下标；满时返回 NoSlot。
    template<typename... Args>
    size_type emplace(Args &&... Arguments) {
        std::lock_guard<std::mutex> Lock(Mutex);
        if (Pool.isFull())
            return NoSlot;
        return Pool.getSlotIndex(Pool.append(std::forward<Args>(Arguments)...));
    }

    // @brief 取得下标对应的对象指针。
    // @notice 槽位校验在锁内进行(池元数据无数据竞争); 返回后指针所指向对象的
    //         并发访问仍由调用方保证: 在 release 之前不得让其它线程修改该槽位.
    pointer get(size_type Index) {
        std::lock_guard<std::mutex> Lock(Mutex);
        return &*Pool.getIterator(Index);
    }

    // @brief 线程安全地释放对象。
    void release(size_type Index) {
        std::lock_guard<std::mutex> Lock(Mutex);
        Pool.erase(Pool.getIterator(Index));
    }

    size_type size() const {
        std::lock_guard<std::mutex> Lock(Mutex);
        return Pool.size();
    }

    size_type capacity() const {
        return Capacity;
    }

    size_type getFreeCount() const {
        std::lock_guard<std::mutex> Lock(Mutex);
        return Pool.getFreeCount();
    }

    bool empty() const {
        std::lock_guard<std::mutex> Lock(Mutex);
        return Pool.empty();
    }

    bool isFull() const {
        std::lock_guard<std::mutex> Lock(Mutex);
        return Pool.isFull();
    }
};

/**
 * @brief 非成员比较运算符（对有效元素按字典序比较）。
 */
template<typename Type, typename Allocator,
         template <typename, typename> class Container>
bool operator==(stable_sequence<Type, Allocator, Container> const &Lhs,
                stable_sequence<Type, Allocator, Container> const &Rhs) {
    if (Lhs.size() != Rhs.size())
        return false;
    return std::equal(Lhs.begin(), Lhs.end(), Rhs.begin());
}

template<typename Type, typename Allocator,
         template <typename, typename> class Container>
bool operator!=(stable_sequence<Type, Allocator, Container> const &Lhs,
                stable_sequence<Type, Allocator, Container> const &Rhs) {
    return !(Lhs == Rhs);
}

template<typename Type, typename Allocator,
         template <typename, typename> class Container>
bool operator<(stable_sequence<Type, Allocator, Container> const &Lhs,
               stable_sequence<Type, Allocator, Container> const &Rhs) {
    return std::lexicographical_compare(Lhs.begin(),
                                        Lhs.end(),
                                        Rhs.begin(),
                                        Rhs.end());
}

template<typename Type, typename Allocator,
         template <typename, typename> class Container>
bool operator>(stable_sequence<Type, Allocator, Container> const &Lhs,
               stable_sequence<Type, Allocator, Container> const &Rhs) {
    return Rhs < Lhs;
}

template<typename Type, typename Allocator,
         template <typename, typename> class Container>
bool operator<=(stable_sequence<Type, Allocator, Container> const &Lhs,
                stable_sequence<Type, Allocator, Container> const &Rhs) {
    return !(Rhs < Lhs);
}

template<typename Type, typename Allocator,
         template <typename, typename> class Container>
bool operator>=(stable_sequence<Type, Allocator, Container> const &Lhs,
                stable_sequence<Type, Allocator, Container> const &Rhs) {
    return !(Lhs < Rhs);
}

/**
 * @brief std::swap 支持。
 */
template<typename Type, typename Allocator,
         template <typename, typename> class Container>
void swap(stable_sequence<Type, Allocator, Container> &Lhs,
          stable_sequence<Type, Allocator, Container> &Rhs) noexcept(noexcept(Lhs.swap(Rhs))) {
    Lhs.swap(Rhs);
}

} // namespace pebble::foundation

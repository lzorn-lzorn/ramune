#pragma once

#include <algorithm>
#include <cassert>
#include <concepts>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>
#include <foundation/exception.hpp>

namespace pebble::foundation{

/**
 * @brief 内联存储: 以无符号字符数组提供对齐正确的原始存储
 * @note N == 0 特化为空结构(空基优化)
 */
template <typename Ty, u32 N>
struct inlined_storage {
    alignas(Ty) unsigned char InlineElts[N * sizeof(Ty)];
};

template <typename Ty>
struct inlined_storage<Ty, 0> {
};

/**
 * @brief 带内联缓冲区的小型动态数组(类 boost::small_vector)
 * @tparam ValueType    元素类型
 * @tparam InlineCount  内联元素个数(≤ InlineCount 时不触发堆分配)
 * @tparam AllocatorType 堆扩展所用分配器(默认 std::allocator)
 *
 * 语义: 元素数不超过 InlineCount 时使用对象内存储; 超出后自动切换到
 * 分配器管理的堆存储; shrink() 可将元素迁回内联存储并释放堆内存.
 * 迭代器/指针在 grow/shrink 后失效(与标准容器一致).
 */
template <typename ValueType, u32 InlineCount = 0, typename AllocatorType = std::allocator<ValueType> >
class inlined_array : private inlined_storage<ValueType, InlineCount> {
    using storage_type = inlined_storage<ValueType, InlineCount>;

public:
    // ── 标准一致的成员类型 ──────────────────────────────────────────────
    using value_type             = ValueType;
    using allocator_type         = AllocatorType;
    using size_type              = typename std::allocator_traits<allocator_type>::size_type;
    using difference_type        = typename std::allocator_traits<allocator_type>::difference_type;
    using reference              = value_type &;
    using const_reference        = value_type const &;
    using pointer                = value_type *;
    using const_pointer          = value_type const *;
    using iterator               = value_type *;
    using const_iterator         = value_type const *;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    using allocator_traits = std::allocator_traits<allocator_type>;

    using propagate_on_container_copy_assignment = typename allocator_traits::propagate_on_container_copy_assignment;
    using propagate_on_container_move_assignment = typename allocator_traits::propagate_on_container_move_assignment;
    using propagate_on_container_swap            = typename allocator_traits::propagate_on_container_swap;
    using is_always_equal                        = typename allocator_traits::is_always_equal;

    /// 内联容量(编译期常量)
    static constexpr size_type InlineCapacity = InlineCount;

private:
    [[no_unique_address]] AllocatorType Alloc     = {};
    value_type*                        Begin     = nullptr;
    size_type                          Size      = 0;
    size_type                          Capacity  = 0;
    bool                               UsingHeap = false;

    value_type* inlineBegin() noexcept {
        if constexpr (InlineCount == 0) {
            return nullptr;
        } else {
            return reinterpret_cast<value_type *>(this->InlineElts);
        }
    }
    value_type const* inlineBegin() const noexcept {
        if constexpr (InlineCount == 0) {
            return nullptr;
        } else {
            return reinterpret_cast<value_type const *>(this->InlineElts);
        }
    }

public:
    // ── 构造 ─────────────────────────────────────────────────────────────
    inlined_array() noexcept(std::is_nothrow_default_constructible_v<allocator_type>)
        : Alloc(), Begin(inlineBegin()), Size(0), Capacity(InlineCount), UsingHeap(false) {
    }

    explicit inlined_array(allocator_type const& InAlloc) noexcept(std::is_nothrow_copy_constructible_v<allocator_type>)
        : Alloc(InAlloc), Begin(inlineBegin()), Size(0), Capacity(InlineCount), UsingHeap(false) {
    }

    explicit inlined_array(size_type Count)
        : inlined_array() {
        resize(Count);
    }

    inlined_array(size_type Count, allocator_type const& InAlloc)
        : inlined_array(InAlloc) {
        resize(Count);
    }

    inlined_array(size_type Count, value_type const& Value)
        : inlined_array() {
        resize(Count, Value);
    }

    inlined_array(size_type Count, value_type const& Value, allocator_type const& InAlloc)
        : inlined_array(InAlloc) {
        resize(Count, Value);
    }

    template <std::input_iterator IteratorType>
    inlined_array(IteratorType First, IteratorType Last)
        : inlined_array() {
        append(First, Last);
    }

    template <std::input_iterator IteratorType>
    inlined_array(IteratorType First, IteratorType Last, allocator_type const& InAlloc)
        : inlined_array(InAlloc) {
        append(First, Last);
    }

    inlined_array(std::initializer_list<value_type> IL)
        : inlined_array() {
        append(IL);
    }

    inlined_array(std::initializer_list<value_type> IL, allocator_type const& InAlloc)
        : inlined_array(InAlloc) {
        append(IL);
    }

    template <std::ranges::input_range RangesType>
        requires std::convertible_to<std::ranges::range_reference_t<RangesType>, value_type>
    inlined_array(std::from_range_t, RangesType&& Ranges)
        : inlined_array() {
        append(std::forward<RangesType>(Ranges));
    }

    template <std::ranges::input_range RangesType>
        requires std::convertible_to<std::ranges::range_reference_t<RangesType>, value_type>
    inlined_array(std::from_range_t, RangesType&& Ranges, allocator_type const& InAlloc)
        : inlined_array(InAlloc) {
        append(std::forward<RangesType>(Ranges));
    }

    inlined_array(const inlined_array& Other)
        : Alloc(allocator_traits::select_on_container_copy_construction(Other.Alloc)),
          Begin(inlineBegin()), Size(0), Capacity(InlineCount), UsingHeap(false) {
        copyFrom(Other);
    }

    inlined_array(const inlined_array& Other, allocator_type const& InAlloc)
        : Alloc(InAlloc), Begin(inlineBegin()), Size(0), Capacity(InlineCount), UsingHeap(false) {
        copyFrom(Other);
    }

    inlined_array(inlined_array&& Other) noexcept(
        std::is_nothrow_move_constructible_v<allocator_type> &&
        std::is_nothrow_move_constructible_v<value_type>)
        : Alloc(std::move(Other.Alloc)), Begin(inlineBegin()), Size(0), Capacity(InlineCount), UsingHeap(false) {
        moveInto(std::move(Other));
    }

    inlined_array(inlined_array&& Other, allocator_type const& InAlloc)
        : Alloc(InAlloc), Begin(inlineBegin()), Size(0), Capacity(InlineCount), UsingHeap(false) {
        if (Alloc == Other.Alloc) {
            moveInto(std::move(Other));
        } else {
            // 分配器不相等: 只能用本对象分配器逐个移动
            moveFromWithAlloc(std::move(Other));
        }
    }

    ~inlined_array() {
        releaseAllElements();
    }

    // ── 赋值 ─────────────────────────────────────────────────────────────
    inlined_array& operator=(const inlined_array& Other) {
        if (this == &Other) {
            return *this;
        }
        if constexpr (propagate_on_container_copy_assignment::value) {
            if (Alloc != Other.Alloc) {
                releaseAllElements();
                Alloc = Other.Alloc;
            }
        }
        clear();
        copyFrom(Other);
        return *this;
    }

    inlined_array& operator=(inlined_array&& Other) noexcept(
        (propagate_on_container_move_assignment::value || is_always_equal::value) &&
        std::is_nothrow_move_constructible_v<value_type>)
    {
        if (this == &Other) {
            return *this;
        }
        if constexpr (propagate_on_container_move_assignment::value) {
            releaseAllElements();
            Alloc = std::move(Other.Alloc);
            moveInto(std::move(Other));
        } else if (Alloc == Other.Alloc) {
            releaseAllElements();
            moveInto(std::move(Other));
        } else {
            releaseAllElements();
            moveFromWithAlloc(std::move(Other));
        }
        return *this;
    }

    inlined_array& operator=(std::initializer_list<value_type> IL) {
        assign(IL.begin(), IL.end());
        return *this;
    }

    // ── 迭代器 ───────────────────────────────────────────────────────────
    iterator               begin()        noexcept { return Begin; }
    const_iterator         begin()  const noexcept { return Begin; }
    const_iterator         cbegin() const noexcept { return Begin; }
    iterator               end()          noexcept { return Begin + Size; }
    const_iterator         end()    const noexcept { return Begin + Size; }
    const_iterator         cend()   const noexcept { return Begin + Size; }

    reverse_iterator       rbegin()        noexcept { return reverse_iterator(end()); }
    const_reverse_iterator rbegin()  const noexcept { return const_reverse_iterator(end()); }
    const_reverse_iterator crbegin() const noexcept { return const_reverse_iterator(end()); }
    reverse_iterator       rend()          noexcept { return reverse_iterator(begin()); }
    const_reverse_iterator rend()    const noexcept { return const_reverse_iterator(begin()); }
    const_reverse_iterator crend()   const noexcept { return const_reverse_iterator(begin()); }

    [[nodiscard]] bool      empty()             const noexcept { return Size == 0; }
    [[nodiscard]] size_type size()              const noexcept { return Size; }
    [[nodiscard]] size_type capacity()          const noexcept { return Capacity; }
    [[nodiscard]] size_type max_size()          const noexcept { return allocator_traits::max_size(Alloc); }
    [[nodiscard]] usize     getCapacityInBytes() const noexcept { return static_cast<usize>(Capacity) * sizeof(value_type); }
    /// 当前是否使用内联存储(元素可全部放入对象内部)
    [[nodiscard]] bool      isInlined()        const noexcept { return !UsingHeap; }

    void reserve(size_type Count) {
        if (Count > Capacity) {
            grow(Count);
        }
    }

    // ── 元素访问 ─────────────────────────────────────────────────────────
    reference       operator[](size_type Index)       noexcept { return Begin[Index]; }
    const_reference operator[](size_type Index) const noexcept { return Begin[Index]; }

    reference at(size_type Index) {
        if (Index >= Size) [[unlikely]] {
            raiseOutOfRange("inlined_array::at: 索引 {} 越界 (size = {})", Index, Size);
        }
        return Begin[Index];
    }

    const_reference at(size_type Index) const {
        if (Index >= Size) [[unlikely]] {
            raiseOutOfRange("inlined_array::at: 索引 {} 越界 (size = {})", Index, Size);
        }
        return Begin[Index];
    }

    reference       front()       noexcept { return *Begin; }
    const_reference front() const noexcept { return *Begin; }
    reference       back()        noexcept { return *(Begin + Size - 1); }
    const_reference back()  const noexcept { return *(Begin + Size - 1); }

    pointer       data()       noexcept { return Begin; }
    const_pointer data() const noexcept { return Begin; }

    // ── 修改器 ───────────────────────────────────────────────────────────
    template <typename... Args>
        requires std::constructible_from<value_type, Args&&...>
    reference emplace(Args&&... Params) {
        if (Size == Capacity) {
            grow();
        }
        std::construct_at(Begin + Size, std::forward<Args>(Params)...);
        ++Size;
        return *(Begin + Size - 1);
    }

    // ── append: 尾部追加(拷贝/移动/填充/迭代器/范围) ─────────────────────
    reference append(const value_type& Value) { return emplace(Value); }
    reference append(value_type&& Value)      { return emplace(std::move(Value)); }

    void append(size_type Count, const value_type& Value) {
        insert(end(), Count, Value);
    }

    template <std::input_iterator IteratorType>
    void append(IteratorType First, IteratorType Last) {
        insert(end(), First, Last);
    }

    void append(std::initializer_list<value_type> IL) {
        insert(end(), IL);
    }

    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
              && (!std::convertible_to<R, value_type>)
    void append(R&& Range) {
        insert(end(), std::forward<R>(Range));
    }

    void pop() {
        assert(Size > 0);
        --Size;
        std::destroy_at(Begin + Size);
    }

    void clear() noexcept {
        destroyRange(Begin, Begin + Size);
        Size = 0;
    }

    // 指定位置原地构造(emplace-at-position)
    template <typename... Args>
        requires std::constructible_from<value_type, Args&&...>
    iterator insert(const_iterator Position, Args&&... Params) {
        size_type const Idx = static_cast<size_type>(Position - cbegin());
        if (Size == Capacity) {
            grow(Size + 1);
        }
        if (Idx == Size) {
            std::construct_at(Begin + Idx, std::forward<Args>(Params)...);
            ++Size;
            return Begin + Idx;
        }
        // 尾部临时构造 → 右移 → 覆盖 Idx
        std::construct_at(Begin + Size, std::move_if_noexcept(*(Begin + Size - 1)));
        ++Size;
        std::move_backward(Begin + Idx, Begin + Size - 2, Begin + Size - 1);
        value_type Tmp(std::forward<Args>(Params)...);
        Begin[Idx] = std::move(Tmp);
        return Begin + Idx;
    }

    iterator insert(const_iterator Position, size_type Count, const value_type& Value) {
        return insertImpl(Position, Count, Value);
    }

    template <std::forward_iterator IteratorType>
        requires std::constructible_from<value_type, std::iter_reference_t<IteratorType>>
    iterator insert(const_iterator Position, IteratorType First, IteratorType Last) {
        size_type const Idx = static_cast<size_type>(Position - cbegin());
        size_type const Count = static_cast<size_type>(std::distance(First, Last));
        if (Count == 0) [[unlikely]] {
            return Begin + Idx;
        }
        if (Size + Count > Capacity) {
            grow(Size + Count);
        }
        // 尾部 staging 构造 → 右移 → 从源重新拷贝回填
        value_type* const OldEnd = Begin + Size;
        value_type*       Tail   = OldEnd;
        {
            auto Rollback = fail_guard([this, OldEnd, &Tail] {
                destroyRange(OldEnd, Tail);
            });
            for (IteratorType It = First; It != Last; ++It, ++Tail) {
                std::construct_at(Tail, *It);
            }
        }
        std::move_backward(Begin + Idx, OldEnd, OldEnd + Count);
        std::copy(First, Last, Begin + Idx);
        Size += Count;
        return Begin + Idx;
    }

    iterator insert(const_iterator Position, std::initializer_list<value_type> IL) {
        return insert(Position, IL.begin(), IL.end());
    }

    iterator erase(const_iterator Position) {
        size_type const Idx = static_cast<size_type>(Position - cbegin());
        std::move(Begin + Idx + 1, Begin + Size, Begin + Idx);
        --Size;
        std::destroy_at(Begin + Size);
        return Begin + Idx;
    }

    iterator erase(const_iterator First, const_iterator Last) {
        size_type const IFirst = static_cast<size_type>(First - cbegin());
        size_type const ILast  = static_cast<size_type>(Last - cbegin());
        if (IFirst == ILast) [[unlikely]] {
            return Begin + IFirst;
        }
        std::move(Begin + ILast, Begin + Size, Begin + IFirst);
        destroyRange(Begin + Size - (ILast - IFirst), Begin + Size);
        Size -= ILast - IFirst;
        return Begin + IFirst;
    }

    void resize(size_type Count) {
        if (Count < Size) {
            destroyRange(Begin + Count, Begin + Size);
            Size = Count;
        } else if (Count > Size) {
            if (Count > Capacity) {
                grow(Count);
            }
            value_type* Current = Begin + Size;
            auto Rollback = fail_guard([this, &Current] {
                destroyRange(Begin + Size, Current);
            });
            for (; Current != Begin + Count; ++Current) {
                std::construct_at(Current);
            }
            Size = Count;
        }
    }

    void resize(size_type Count, const value_type& Value) {
        if (Count < Size) {
            destroyRange(Begin + Count, Begin + Size);
            Size = Count;
        } else if (Count > Size) {
            if (Count > Capacity) {
                grow(Count);
            }
            value_type* Current = Begin + Size;
            auto Rollback = fail_guard([this, &Current] {
                destroyRange(Begin + Size, Current);
            });
            for (; Current != Begin + Count; ++Current) {
                std::construct_at(Current, Value);
            }
            Size = Count;
        }
    }

    void assign(size_type Count, const value_type& Value) {
        clear();
        if (Count > Capacity) {
            grow(Count);
        }
        value_type* Current = Begin;
        auto Rollback = fail_guard([this, &Current] {
            destroyRange(Begin, Current);
        });
        for (size_type I = 0; I < Count; ++I, ++Current) {
            std::construct_at(Current, Value);
        }
        Size = Count;
    }

    template <std::input_iterator IteratorType>
    void assign(IteratorType First, IteratorType Last) {
        clear();
        if constexpr (std::forward_iterator<IteratorType>) {
            reserve(static_cast<size_type>(std::distance(First, Last)));
        }
        for (; First != Last; ++First) {
            emplace(*First);
        }
    }

    void assign(std::initializer_list<value_type> IL) {
        assign(IL.begin(), IL.end());
    }

    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
              && (!std::convertible_to<R, value_type>)
    void assign(R&& Range) {
        clear();
        append(std::forward<R>(Range));
    }

    // ── insert: 位置插入(原地构造/填充/迭代器/范围) ──────────────────────
    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
              && (!std::convertible_to<R, value_type>)
    iterator insert(const_iterator Position, R&& Range) {
        size_type const Idx = static_cast<size_type>(Position - cbegin());
        if constexpr (std::ranges::forward_range<R> && std::ranges::sized_range<R>) {
            size_type const Count = static_cast<size_type>(std::ranges::size(Range));
            if (Count == 0) [[unlikely]] {
                return Begin + Idx;
            }
            if (Size + Count > Capacity) {
                grow(Size + Count);
            }
            value_type* const OldEnd = Begin + Size;
            value_type*       Tail   = OldEnd;
            {
                auto Rollback = fail_guard([this, OldEnd, &Tail] {
                    destroyRange(OldEnd, Tail);
                });
                for (auto&& Elt : Range) {
                    std::construct_at(Tail, std::forward<decltype(Elt)>(Elt));
                    ++Tail;
                }
            }
            std::move_backward(Begin + Idx, OldEnd, OldEnd + Count);
            std::ranges::copy(Range, Begin + Idx);
            Size += Count;
            return Begin + Idx;
        } else {
            // 单遍范围: 先收集到临时再走 forward 路径
            // (直接 emplace 收集, 避免 from_range → append → insert 的递归)
            inlined_array<value_type, 0> Tmp;
            for (auto&& Elt : Range) {
                Tmp.emplace(std::forward<decltype(Elt)>(Elt));
            }
            return insert(Position, Tmp.begin(), Tmp.end());
        }
    }

    // ── prepend: 头部追加 ──────────────────────────────────────────────
    iterator prepend(const value_type& Value) { return insert(begin(), Value); }
    iterator prepend(value_type&& Value)      { return insert(begin(), std::move(Value)); }

    template <std::input_iterator IteratorType>
    iterator prepend(IteratorType First, IteratorType Last) {
        return insert(begin(), First, Last);
    }

    iterator prepend(std::initializer_list<value_type> IL) {
        return insert(begin(), IL);
    }

    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
              && (!std::convertible_to<R, value_type>)
    iterator prepend(R&& Range) {
        return insert(begin(), std::forward<R>(Range));
    }

    // ── 收缩回内联存储 ───────────────────────────────────────────────────
    void shrink() {
        if (!UsingHeap) {
            return;
        }
        if (Size <= InlineCount) {
            // 迁回内联存储: 成功后销毁堆上的 moved-from 元素并释放
            value_type* Current = inlineBegin();
            auto Rollback = fail_guard([this, &Current] {
                destroyRange(inlineBegin(), Current);
            });
            for (value_type* Src = Begin; Src != Begin + Size; ++Src, ++Current) {
                std::construct_at(Current, std::move_if_noexcept(*Src));
            }
            destroyRange(Begin, Begin + Size);
            allocator_traits::deallocate(Alloc, Begin, Capacity);
            Begin     = inlineBegin();
            Capacity  = InlineCount;
            UsingHeap = false; // Size 保持不变
        } else if (Size < Capacity) {
            // 收缩堆容量到恰好 Size
            size_type const NewCapacity = Size;
            value_type* NewBegin = allocate(NewCapacity);
            auto Rollback = fail_guard([this, NewBegin, NewCapacity] {
                allocator_traits::deallocate(Alloc, NewBegin, NewCapacity);
            });
            relocateTo(NewBegin);
            allocator_traits::deallocate(Alloc, Begin, Capacity);
            Begin    = NewBegin;
            Capacity = NewCapacity;
            UsingHeap = true;
        }
    }

    // ── swap ─────────────────────────────────────────────────────────────
    void swap(inlined_array& Other) noexcept(
        std::is_nothrow_move_constructible_v<inlined_array> &&
        std::is_nothrow_move_assignable_v<inlined_array>)
    {
        if constexpr (propagate_on_container_swap::value) {
            using std::swap;
            swap(Alloc, Other.Alloc);
        } else {
            // 分配器不传播且不相等: 行为未定义(与标准容器一致), 断言拦截
            assert(Alloc == Other.Alloc);
        }
        inlined_array Tmp(std::move(*this));
        *this = std::move(Other);
        Other = std::move(Tmp);
    }

    friend void swap(inlined_array& A, inlined_array& B) noexcept(noexcept(A.swap(B))) {
        A.swap(B);
    }

    // ── 分配器 ───────────────────────────────────────────────────────────
    allocator_type getAllocator() const noexcept {
        return Alloc;
    }

    // ── 比较 ─────────────────────────────────────────────────────────────
    friend bool operator==(const inlined_array& A, const inlined_array& B)
        requires std::equality_comparable<value_type>
    {
        return A.size() == B.size() &&
               std::equal(A.begin(), A.end(), B.begin());
    }

    friend auto operator<=>(const inlined_array& A, const inlined_array& B)
        requires requires (const value_type& X, const value_type& Y) { X <=> Y; }
    {
        return std::lexicographical_compare_three_way(
            A.begin(), A.end(), B.begin(), B.end());
    }

private:
    // ── 内存管理 ─────────────────────────────────────────────────────────
    value_type* allocate(size_type Count) {
        if (Count > max_size()) [[unlikely]] {
            raiseLengthError("inlined_array: 请求容量 {} 超过 max_size() = {}", Count, max_size());
        }
        value_type* Ptr = allocator_traits::allocate(Alloc, Count);
        if (!Ptr) [[unlikely]] {
            raiseBadAlloc("inlined_array: 分配 {} 个元素失败", Count);
        }
        return Ptr;
    }

    // 新容量: 至少 MinCount, 以 2*Capacity+1 增长; 溢出时饱和并交由 max_size 拦截
    size_type calNewCapacity(size_type MinCount) {
        size_type const Max = (std::numeric_limits<size_type>::max)();
        if (MinCount > Max) [[unlikely]] {
            raiseLengthError("inlined_array: 容量需求 {} 超过上限", MinCount);
        }
        size_type NewCapacity = (Capacity > (Max - 1) / 2) ? Max : Capacity * 2 + 1;
        if (NewCapacity < MinCount) {
            NewCapacity = MinCount;
        }
        return NewCapacity;
    }

    // 扩容: 新存储上重建元素, 成功后提交(强异常保证)
    void grow(size_type MinCount = 0) {
        size_type const NewCapacity = calNewCapacity(MinCount);
        value_type* NewBegin = allocate(NewCapacity);
        auto Rollback = fail_guard([this, NewBegin, NewCapacity] {
            allocator_traits::deallocate(Alloc, NewBegin, NewCapacity);
        });

        if constexpr (std::is_trivially_copyable_v<value_type>) {
            if (Size > 0) {
                std::memcpy(NewBegin, Begin, Size * sizeof(value_type));
            }
        } else {
            relocateTo(NewBegin);
        }

        if (UsingHeap) {
            allocator_traits::deallocate(Alloc, Begin, Capacity);
        }
        Begin     = NewBegin;
        Capacity  = NewCapacity;
        UsingHeap = true;
    }

    // 把当前元素逐个移动构造到 Dest 并销毁旧元素(失败回滚已构造部分)
    void relocateTo(value_type* Dest) {
        value_type* Current = Dest;
        auto Rollback = fail_guard([this, Dest, &Current] {
            destroyRange(Dest, Current);
        });
        for (value_type* Src = Begin; Src != Begin + Size; ++Src, ++Current) {
            std::construct_at(Current, std::move_if_noexcept(*Src));
        }
        destroyRange(Begin, Begin + Size);
    }

    void destroyRange(value_type* First, value_type* Last) noexcept {
        if constexpr (!std::is_trivially_destructible_v<value_type>) {
            for (; First != Last; ++First) {
                std::destroy_at(First);
            }
        }
    }

    void releaseAllElements() noexcept {
        destroyRange(Begin, Begin + Size);
        if (UsingHeap) {
            allocator_traits::deallocate(Alloc, Begin, Capacity);
        }
        Begin     = inlineBegin();
        Size      = 0;
        Capacity  = InlineCount;
        UsingHeap = false;
    }

    // 从 Other 接管存储或逐个移动(本对象须为空)
    void moveInto(inlined_array&& Other) {
        if (Other.UsingHeap) {
            Begin     = Other.Begin;
            Size      = Other.Size;
            Capacity  = Other.Capacity;
            UsingHeap = true;
            Other.resetToInline();
            return;
        }
        if (Other.Size > InlineCount) {
            grow(Other.Size);
        }
        value_type* Current = Begin;
        auto Rollback = fail_guard([this, &Current] {
            destroyRange(Begin, Current);
        });
        for (value_type* Src = Other.Begin; Src != Other.Begin + Other.Size; ++Src, ++Current) {
            std::construct_at(Current, std::move_if_noexcept(*Src));
        }
        Size = Other.Size;
        Other.clear();
    }

    // 分配器不相等时的逐个移动(目标用自有分配器)
    void moveFromWithAlloc(inlined_array&& Other) {
        if (Other.Size > Capacity) {
            grow(Other.Size);
        }
        value_type* Current = Begin;
        auto Rollback = fail_guard([this, &Current] {
            destroyRange(Begin, Current);
        });
        for (value_type* Src = Other.Begin; Src != Other.Begin + Other.Size; ++Src, ++Current) {
            std::construct_at(Current, std::move_if_noexcept(*Src));
        }
        Size = Other.Size;
        Other.clear();
    }

    void copyFrom(const inlined_array& Other) {
        if (Other.Size > InlineCount) {
            grow(Other.Size);
        }
        value_type* Current = Begin;
        auto Rollback = fail_guard([this, &Current] {
            destroyRange(Begin, Current);
        });
        for (value_type const* Src = Other.Begin; Src != Other.Begin + Other.Size; ++Src, ++Current) {
            std::construct_at(Current, *Src);
        }
        Size = Other.Size;
    }

    void resetToInline() noexcept {
        Begin     = inlineBegin();
        Size      = 0;
        Capacity  = InlineCount;
        UsingHeap = false;
    }

    // 填充插入: Count 个 Value 副本(staging 算法, 基本保证)
    iterator insertImpl(const_iterator Position, size_type Count, const value_type& Value) {
        size_type const Idx = static_cast<size_type>(Position - cbegin());
        if (Count == 0) [[unlikely]] {
            return Begin + Idx;
        }
        if (Size + Count > Capacity) {
            grow(Size + Count);
        }
        value_type* const OldEnd = Begin + Size;
        value_type*       Tail   = OldEnd;
        {
            auto Rollback = fail_guard([this, OldEnd, &Tail] {
                destroyRange(OldEnd, Tail);
            });
            for (size_type I = 0; I < Count; ++I, ++Tail) {
                std::construct_at(Tail, Value);
            }
        }
        std::move_backward(Begin + Idx, OldEnd, OldEnd + Count);
        for (size_type I = 0; I < Count; ++I) {
            Begin[Idx + I] = Value;
        }
        Size += Count;
        return Begin + Idx;
    }
};

// ── 推导指引 ───────────────────────────────────────────────────────────
template <std::ranges::input_range R>
inlined_array(R&&) -> inlined_array<std::ranges::range_value_t<R>>;

template <std::ranges::input_range R>
inlined_array(std::from_range_t, R&&) -> inlined_array<std::ranges::range_value_t<R>>;

template <std::ranges::input_range R, typename Alloc>
inlined_array(std::from_range_t, R&&, Alloc) -> inlined_array<std::ranges::range_value_t<R>, 0, Alloc>;

} // namespace pebble::foundation

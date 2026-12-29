#pragma once

#include <algorithm>
#include <compare>
#include <concepts>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>

namespace pebble::foundation{
template<typename ValueType, typename AllocatorType = std::allocator<ValueType> >
class dynamic_array {
public:
    using value_type       = ValueType;
    using allocator_type   = AllocatorType;
    using allocator_traits = std::allocator_traits<allocator_type>;
    using size_type        = typename allocator_traits::size_type;
    using difference_type  = typename allocator_traits::difference_type;
    using reference        = value_type &;
    using const_reference  = value_type const &;
    using pointer          = value_type *;
    using const_pointer    = value_type const *;

private:
    template<typename Pointer>
    struct iterator_t {
        using iterator_concept  = std::random_access_iterator_tag;
        using iterator_category = std::random_access_iterator_tag;
        using value_type        = std::iter_value_t<Pointer>;
        using difference_type   = std::iter_difference_t<Pointer>;
        using pointer           = Pointer;
        using reference         = std::iter_reference_t<Pointer>;

        constexpr iterator_t() noexcept = default;

        constexpr explicit iterator_t(Pointer Raw) noexcept
            : Ptr(Raw) {
        }

        template<typename OtherIterator>
            requires (!std::same_as<OtherIterator, Pointer>) && std::convertible_to<OtherIterator, Pointer>
        constexpr iterator_t(iterator_t<OtherIterator> const &Other) noexcept
            : Ptr(Other.base()) {
        }

        constexpr Pointer base() const noexcept {
            return Ptr;
        }

        constexpr reference operator*() const noexcept {
            return *Ptr;
        }

        constexpr pointer operator->() const noexcept {
            return Ptr;
        }

        constexpr reference operator[](difference_type N) const noexcept {
            return Ptr[N];
        }

        constexpr iterator_t &operator++() noexcept {
            ++Ptr;
            return *this;
        }

        constexpr iterator_t operator++(int) noexcept {
            auto t = *this;
            ++Ptr;
            return t;
        }

        constexpr iterator_t &operator--() noexcept {
            --Ptr;
            return *this;
        }

        constexpr iterator_t operator--(int) noexcept {
            auto t = *this;
            --Ptr;
            return t;
        }

        constexpr iterator_t &operator+=(difference_type N) noexcept {
            Ptr += N;
            return *this;
        }

        constexpr iterator_t &operator-=(difference_type N) noexcept {
            Ptr -= N;
            return *this;
        }

        friend constexpr iterator_t operator+(iterator_t it, difference_type N) noexcept {
            return iterator_t{it.Ptr + N};
        }

        friend constexpr iterator_t operator+(difference_type N, iterator_t it) noexcept {
            return iterator_t{it.Ptr + N};
        }

        friend constexpr iterator_t operator-(iterator_t it, difference_type N) noexcept {
            return iterator_t{it.Ptr - N};
        }

        friend constexpr difference_type operator-(const iterator_t &A,
                                                   const iterator_t &B) noexcept {
            return A.Ptr - B.Ptr;
        }

        friend constexpr bool operator==(const iterator_t &A,
                                         const iterator_t &B) noexcept {
            return A.Ptr == B.Ptr;
        }

        friend constexpr auto operator<=>(const iterator_t &A,
                                          const iterator_t &B) noexcept {
            return A.Ptr <=> B.Ptr;
        }

    private:
        Pointer Ptr;
    };

public:
    using iterator               = iterator_t<pointer>;
    using const_iterator         = iterator_t<const_pointer>;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    dynamic_array() noexcept(std::is_nothrow_default_constructible_v<AllocatorType>) = default;
    explicit dynamic_array(dynamic_array const& Alloc) noexcept : Allocator(Alloc) {}
    explicit dynamic_array(size_type N, AllocatorType const& Alloc = AllocatorType{}) noexcept
        : Allocator(Alloc) {
        if (N == 0) [[unlikely]] {
            return;
        }

        auto Rollback = fail_guard([this, N] {
            deallocate(Begin, N);
            Begin    = nullptr;
            End      = nullptr;
            Capacity = nullptr;
        });

        Begin = allocate(N);
        Capacity = Begin + N;
        End = constructNDefaultValue(Begin, N);
    }

    dynamic_array(size_type N, value_type const& Value, AllocatorType const& Alloc = AllocatorType{}) noexcept
        : Allocator(Alloc) {
        if (N == 0) [[unlikely]] {
            return;
        }

        auto Rollback = fail_guard([this, N] {
            deallocate(Begin, N);
            Begin    = nullptr;
            End      = nullptr;
            Capacity = nullptr;
        });

        Begin = allocate(N);
        Capacity = Begin + N;
        End = constructNValue(Begin, N,Value);
    }

    template <std::input_iterator IteratorType>
    dynamic_array(IteratorType First, IteratorType Last, AllocatorType const& Alloc = AllocatorType {})
        : Allocator(Alloc) {
        if constexpr (std::forward_iterator<IteratorType>) {
            auto N = static_cast<size_type>(std::distance(First, Last));
            if (N == 0) [[unlikely]] {
                return;
            }

            auto Rollback = fail_guard([this, N] {
                deallocate(Begin, N);
                Begin    = nullptr;
                End      = nullptr;
                Capacity = nullptr;
            });

            Begin = allocate(N);
            Capacity = Begin + N;
            End = constructFromIterator(Begin, First, Last);
        } else {
            for (; First != Last; ++First) {
                emplace(*First);
            }
        }
    }

    dynamic_array(std::initializer_list<value_type> IL, AllocatorType const& Alloc = AllocatorType{}) noexcept
        : Allocator(Alloc) {
        auto N = IL.size();
        if (N == 0) [[unlikely]] {
            return;
        }

        auto Rollback = fail_guard([this, N] {
            deallocate(Begin, N);
            Begin    = nullptr;
            End      = nullptr;
            Capacity = nullptr;
        });

        Begin = allocate(N);
        Capacity = Begin + N;
        End = constructFromIterator(Begin, IL.begin(), IL.end());
    }

    template <std::ranges::input_range RangesType>
        requires std::convertible_to<std::ranges::range_reference_t<RangesType>, value_type>
    dynamic_array(std::from_range_t, RangesType&& Ranges, const AllocatorType& Alloc = AllocatorType{})
        : Allocator(Alloc) {
        if constexpr (std::ranges::forward_range<RangesType> && std::ranges::sized_range<RangesType>) {
            reserve(std::ranges::size(Ranges));
        }
        for (auto&& E : Ranges) {
            emplace(std::forward<decltype(E)>(E));
        }
    }

    dynamic_array(const dynamic_array& Other)
    : Allocator(allocator_traits::select_on_container_copy_construction(Other.Allocator))
    {
        auto N = Other.size();
        if (N == 0) [[unlikely]] {
            return;
        }

        auto Rollback = fail_guard([this, N] {
            deallocate(Begin, N);
            Begin    = nullptr;
            End      = nullptr;
            Capacity = nullptr;
        });
        Begin    = allocate(N);
        Capacity = Begin + N;
        End      = constructFromIterator(Begin, Other.begin(), Other.end());
    }

    dynamic_array(const dynamic_array& Other, const std::type_identity_t<AllocatorType>& Alloc) : Allocator(Alloc) {
        auto N = Other.size();
        if (N == 0) [[unlikely]] {
            return;
        }
        
        auto Rollback = fail_guard([this, N] {
            deallocate(Begin, N);
            Begin    = nullptr;
            End      = nullptr;
            Capacity = nullptr;
        });
        Begin    = allocate(N);
        Capacity = Begin + N;
        End      = constructFromIterator(Begin, Other.begin(), Other.end());
    }

    dynamic_array(dynamic_array&& Other) noexcept : Allocator(std::move(Other.Allocator)) {
        Begin    = std::exchange(Other.Begin, nullptr);
        End      = std::exchange(Other.End,   nullptr);
        Capacity = std::exchange(Other.Capacity,   nullptr);
    }

    dynamic_array(dynamic_array&& Other, const std::type_identity_t<AllocatorType>& Alloc) : Allocator(Alloc) {
        if (Allocator == Other.Allocator) {
            Begin    = std::exchange(Other.Begin, nullptr);
            End      = std::exchange(Other.End,   nullptr);
            Capacity = std::exchange(Other.Capacity,   nullptr);
        } else {
            // allocator 不相等：只能逐个移动
            reserve(Other.size());
            for (auto&& E : Other) {
                emplace(std::move(E));
            }
            Other.clear();
        }
    }

    ~dynamic_array() {
        releaseAllElements();
    }

    dynamic_array& operator=(dynamic_array const& Other) {
        if (this == &Other) {
            return *this;
        }

        if constexpr (allocator_traits::propagate_on_container_copy_assignment::value) {
            if (Allocator != Other.Allocator) {
                releaseAllElements();
                Allocator = Other.Allocator;
            }
        }
        assign(Other.begin(), Other.end());
        return *this;
    }

    dynamic_array& operator=(dynamic_array&& Other) noexcept(
        allocator_traits::propagate_on_container_move_assignment::value ||
        allocator_traits::is_always_equal::value)
    {
        if (this == &Other) {
            return *this;
        }

        if constexpr (allocator_traits::propagate_on_container_move_assignment::value) {
            releaseAllElements();
            Allocator = std::move(Other.Allocator);
            Begin     = std::exchange(Other.Begin, nullptr);
            End       = std::exchange(Other.End,   nullptr);
            Capacity  = std::exchange(Other.Capacity,   nullptr);
        } else if (Allocator == Other.Allocator) {
            releaseAllElements();
            Begin    = std::exchange(Other.Begin, nullptr);
            End      = std::exchange(Other.End,   nullptr);
            Capacity = std::exchange(Other.Capacity,   nullptr);
        } else {
            releaseAllElements();
            reserve(Other.size());
            for (auto&& E : Other) {
                emplace(std::move(E));
            }
            Other.clear();
        }
        return *this;
    }

    dynamic_array& operator=(std::initializer_list<value_type> IL) {
        assign(IL.begin(), IL.end());
        return *this;
    }
    
    iterator               begin()        noexcept { return iterator{Begin}; }
    const_iterator         begin()  const noexcept { return const_iterator{Begin}; }
    const_iterator         cbegin() const noexcept { return const_iterator{Begin}; }
    iterator               end()          noexcept { return iterator{End}; }
    const_iterator         end()    const noexcept { return const_iterator{End}; }
    const_iterator         cend()   const noexcept { return const_iterator{End}; }

    reverse_iterator       rbegin()       noexcept { return reverse_iterator{end()}; }
    const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator{end()}; }
    const_reverse_iterator crbegin()const noexcept { return const_reverse_iterator{end()}; }
    reverse_iterator       rend()         noexcept { return reverse_iterator{begin()}; }
    const_reverse_iterator rend()   const noexcept { return const_reverse_iterator{begin()}; }
    const_reverse_iterator crend()  const noexcept { return const_reverse_iterator{begin()}; }

    [[nodiscard]] bool empty() const noexcept { return Begin == End; }
    size_type size()     const noexcept { return Begin ? static_cast<size_type>(End - Begin) : 0; }
    size_type capacity() const noexcept { return Begin ? static_cast<size_type>(Capacity - Begin) : 0; }
    size_type max_size() const noexcept { return allocator_traits::max_size(Allocator); }

    void assign(size_type N, value_type const& Value) {
        size_type OldCapacity = capacity();
        clear();

        if (N > OldCapacity) {
            pointer NewBegin = allocate(N);
            
            auto Rollback = fail_guard([this, N, NewBegin] {
                deallocate(NewBegin, N);
            });
            pointer NewEnd = constructNValue(NewBegin, N, Value);
            deallocate(Begin, N);

            Begin    = NewBegin;
            End      = NewEnd;
            Capacity = NewBegin + N;
        } else {
            End = constructNValue(Begin, N, Value);
        }
    }

    template <std::input_iterator IteratorType>
    void assign(IteratorType First, IteratorType Last) {
        clear();
        if constexpr (std::forward_iterator<IteratorType>) {
            auto N = static_cast<size_type>(std::distance(First, Last));
            if (N > capacity()) {
                reallocate(calNewCapacity(N));
            }
        }
        for (; First != Last; ++First) {
            emplace(*First);
        }
    }

    void assign(std::initializer_list<value_type> IL) {
        assign(IL.begin(), IL.end());
    }

    void reserve(size_type N) {
        if (N <= capacity()) [[unlikely]] {
            return;
        }
        reallocate(N);
    }

    void shrink() {
        if (size() == capacity()) [[unlikely]] {
            return;
        }
        size_type Size = size();
        if (Size == 0) [[unlikely]] {
            releaseAllElements();
            return;
        }
        pointer NewBegin = allocate(Size);
        pointer NewEnd = NewBegin;
        
        auto Rollback = fail_guard([this, NewBegin, NewEnd, Size] {
            destroyRange(NewBegin, NewEnd);
            deallocate(NewBegin, Size);
        });
        for (pointer Current = Begin; Current != End; ++Current, ++NewEnd) {
            allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
        }
        destroyRange(Begin, End);
        deallocate(Begin, capacity());
        Begin    = NewBegin; 
        End      = NewEnd; 
        Capacity = NewBegin + Size;
    }
    reference       operator[](size_type I)       noexcept { return *(Begin + I); }
    const_reference operator[](size_type I) const noexcept { return *(Begin + I); }

    reference at(size_type I) {
        if (I >= size()) {
            // TODO: throw std::out_of_range("dynamic_array::at: 索引越界");
        }
        return (*this)[I];
    }
    const_reference at(size_type I) const {
        if (I >= size()) {
            // TODO: throw std::out_of_range("dynamic_array::at: 索引越界");
        }
        return (*this)[I];
    }
    
    reference       front()       noexcept { return *Begin; }
    const_reference front() const noexcept { return *Begin; }
    reference       back()        noexcept { return *(End - 1); }
    const_reference back()  const noexcept { return *(End - 1); }

    pointer       data()       noexcept { return std::to_address(Begin); }
    const_pointer data() const noexcept { return std::to_address(Begin); }
    
    template <typename... Args>
    reference emplace(Args&&... Params) {
        if (End != Capacity) {
            allocator_traits::construct(Allocator, std::to_address(End), std::forward<Args>(Params)...);
            ++End;
            return *(End - 1);
        }
        growAndEmplace(std::forward<Args>(Params)...);
        return *(End - 1);
    }

    void push(const value_type& x) { emplace(x); }
    void push(value_type&& x)      { emplace(std::move(x)); }

    void pop() {
        --End;
        allocator_traits::destroy(Allocator, std::to_address(End));
    }

    void clear() noexcept {
        destroyRange(Begin, End);
        End = Begin;
    }

    template <typename... Args>
    iterator insert(const_iterator Position, Args&&... args) {
        size_type Idx = static_cast<size_type>(Position - cbegin());
        size_type Size   = size();

        if (End != Capacity) {
            // 有空间
            if (Idx == Size) {
                allocator_traits::construct(Allocator, std::to_address(End), std::forward<Args>(args)...);
                ++End;
            } else {
                // 构造末尾元素 → 右移 → 覆盖 Idx
                allocator_traits::construct(Allocator, std::to_address(End),
                              std::move_if_noexcept(*(End - 1)));
                ++End;
                std::move_backward(Begin + Idx, End - 2, End - 1);
                value_type tmp(std::forward<Args>(args)...);
                Begin[Idx] = std::move(tmp);
            }
            return iterator{Begin + Idx};
        }

        // 需要重分配
        size_type NewCapacity = calNewCapacity(Size + 1);
        pointer NewBegin = allocate(NewCapacity);
        pointer NewEnd = NewBegin;
        try {
            for (pointer Current = Begin; Current != Begin + Idx; ++Current, ++NewEnd)
                allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
            allocator_traits::construct(Allocator, std::to_address(NewEnd), std::forward<Args>(args)...);
            ++NewEnd;
            for (pointer Current = Begin + Idx; Current != End; ++Current, ++NewEnd)
                allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
        } catch (...) {
            destroyRange(NewBegin, NewEnd);
            deallocate(NewBegin, NewCapacity);
            throw;
        }
        destroyRange(Begin, End);
        deallocate(Begin, capacity());
        Begin = NewBegin; End = NewEnd; Capacity = NewBegin + NewCapacity;
        return iterator{Begin + Idx};
    }

    iterator insert(const_iterator Position, const value_type& value) { return insert(Position, value); }
    iterator insert(const_iterator Position, value_type&& value)      { return insert(Position, std::move(value)); }

    iterator insert(const_iterator Position, size_type N, const value_type& value) {
        size_type Idx = static_cast<size_type>(Position - cbegin());
        return insertNValueFill(Idx, N, value);
    }

    template <std::input_iterator It>
    iterator insert(const_iterator Position, It first, It last) {
        size_type Idx = static_cast<size_type>(Position - cbegin());
        if constexpr (std::forward_iterator<It>) {
            auto N = static_cast<size_type>(std::distance(first, last));
            return insertIteratorAt(Idx, first, last, N);
        } else {
            // input_iterator：先收集到临时
            dynamic_array Tmp(first, last);
            return insertIteratorAt(Idx, Tmp.begin(), Tmp.end(), Tmp.size());
        }
    }

    iterator insert(const_iterator Position, std::initializer_list<value_type> IL) {
        return insert(Position, IL.begin(), IL.end());
    }
    
    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
    iterator insertRange(const_iterator Position, R&& Ranges) {
        size_type Idx = static_cast<size_type>(Position - cbegin());
        if constexpr (std::ranges::forward_range<R> && std::ranges::sized_range<R>) {
            return insertIteratorAt(Idx,
                                  std::ranges::begin(Ranges),
                                  std::ranges::end(Ranges),
                                  std::ranges::size(Ranges));
        } else {
            dynamic_array Tmp(std::from_range, std::forward<R>(Ranges));
            return insertIteratorAt(Idx, Tmp.begin(), Tmp.end(), Tmp.size());
        }
    }

    // C++23: appendRange / prependRange / assignRange
    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
    void appendRange(R&& Ranges) {
        if constexpr (std::ranges::sized_range<R>)
            reserve(size() + std::ranges::size(Ranges));
        for (auto&& e : Ranges) emplace_back(std::forward<decltype(e)>(e));
    }

    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
    void prependRange(R&& Ranges) {
        insertRange(begin(), std::forward<R>(Ranges));
    }

    template <std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, value_type>
    void assignRange(R&& Ranges) {
        clear();
        appendRange(std::forward<R>(Ranges));
    }

    iterator erase(const_iterator Position) {
        size_type Idx = static_cast<size_type>(Position - cbegin());
        std::move(Begin + Idx + 1, End, Begin + Idx);
        --End;
        allocator_traits::destroy(Allocator, std::to_address(End));
        return iterator{Begin + Idx};
    }

    iterator erase(const_iterator first, const_iterator last) {
        size_type IFirst = static_cast<size_type>(first - cbegin());
        size_type ILast  = static_cast<size_type>(last  - cbegin());
        std::move(Begin + ILast, End, Begin + IFirst);
        size_type NewSize = size() - (ILast - IFirst);
        destroyRange(Begin + NewSize, End);
        End = Begin + NewSize;
        return iterator{Begin + IFirst};
    }

    // ---- resize ----
    void resize(size_type N) {
        size_type Size = size();
        if (N > Size) {
            if (N > capacity()) reallocate_to(calNewCapacity(N));
            End = construct_n_default(End, N - Size);
        } else if (N < Size) {
            destroyRange(Begin + N, End);
            End = Begin + N;
        }
    }

    void resize(size_type N, const value_type& value) {
        size_type Size = size();
        if (N > Size) {
            if (N <= capacity()) {
                End = constructNValue(End, N - Size, value);
            } else {
                size_type NewCapacity = calNewCapacity(N);
                pointer NewBegin = allocate(NewCapacity);
                pointer NewEnd = NewBegin;
                
                auto Rollback = fail_guard([this, NewBegin, NewEnd, NewCapacity]()-> void {
                    destroyRange(NewBegin, NewEnd);
                    deallocate(NewBegin, NewCapacity);
                });
                
                for (pointer Current = Begin; Current != End; ++Current, ++NewEnd) {
                    allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
                }
                NewEnd = constructNValue(NewEnd, N - Size, value);

                destroyRange(Begin, End);
                deallocate(Begin, capacity());
                Begin    = NewBegin; 
                End      = NewEnd; 
                Capacity = NewBegin + NewCapacity;
            }
        } else if (N < Size) {
            destroyRange(Begin + N, End);
            End = Begin + N;
        }
    }

    // ---- swap ----
    void swap(dynamic_array& other) noexcept(
        allocator_traits::propagate_on_container_swap::value || allocator_traits::is_always_equal::value)
    {
        using std::swap;
        swap(Begin, other.Begin);
        swap(End,   other.End);
        swap(Capacity,   other.Capacity);
        if constexpr (allocator_traits::propagate_on_container_swap::value) {
            swap(Allocator, other.Allocator);
        }
    }

    friend void swap(dynamic_array& A, dynamic_array& B) noexcept(noexcept(A.swap(B))) {
        A.swap(B);
    }

    allocator_type getAllocator() const noexcept { return Allocator; }

    // ========================================================
    // 比较
    // ========================================================
    friend bool operator==(const dynamic_array& A, const dynamic_array& B)
        requires std::equality_comparable<value_type>
    {
        return A.size() == B.size() &&
               std::equal(A.begin(), A.end(), B.begin());
    }

    friend auto operator<=>(const dynamic_array& A, const dynamic_array& B)
        requires requires (const value_type& x, const value_type& y) { x <=> y; }
    {
        return std::lexicographical_compare_three_way(
            A.begin(), A.end(), B.begin(), B.end());
    }
private:
    pointer allocate(size_type N) {
        if (N > max_size()) [[unlikely]] {
            // TODO: 接入异常处理
        }
        return allocator_traits::allocate(Allocator, N);
    }

    void deallocate(pointer Ptr, size_type N) noexcept {
        if (Ptr != nullptr) [[likely]] {
            allocator_traits::deallocate(Allocator, Ptr, N);
        }
    }

    void destroyRange(pointer First, pointer Last) noexcept {
        for (; First != Last; ++First) {
            allocator_traits::destroy(Allocator, std::to_address(First));
        }
    }

    // @brief 默认插入 N 个元素(value-initialization)
    pointer constructNDefaultValue(pointer   First, size_type N)
        noexcept(std::is_nothrow_default_constructible_v<value_type>)
    {
        pointer Current = First;
        auto Rollback   = fail_guard([this, First, Current] {
            destroyRange(First, Current);
        });
        for (; N > 0; --N, ++Current) {
            allocator_traits::construct(Allocator, Current);
        }
        return Current;
    }

    pointer constructNValue(pointer First, size_type N, value_type const& Value)
        noexcept(std::is_nothrow_copy_constructible_v<value_type>)
    {
        pointer Current = First;
        auto Rollback = fail_guard([this, First, Current] {
            destroyRange(First, Current);
        });
        for (; N > 0; --N, ++Current) {
            allocator_traits::construct(Allocator, std::to_address(Current), Value);
        }
        return Current;
    }

    template <typename IteratorType>
        requires std::input_iterator<IteratorType>
            && std::constructible_from<value_type, std::iter_reference_t<IteratorType>>
    pointer constructFromIterator(pointer First, IteratorType In, IteratorType Last)
        noexcept(
            noexcept(std::declval<const IteratorType&>() != std::declval<const IteratorType&>())
            && noexcept(++std::declval<IteratorType&>())
            && noexcept(*std::declval<IteratorType&>())
            && noexcept(std::to_address(std::declval<pointer&>()))
            && noexcept(allocator_traits::construct(
                std::declval<allocator_type&>(),
                std::declval<pointer>(),
                std::declval<std::iter_reference_t<IteratorType>>())
            )
        )
    {
        pointer Current = First;
        auto Rollback = fail_guard([this, First, Current] {
            destroyRange(First, Current);
        });
        for (; In != Last; ++Current, ++In) {
            allocator_traits::construct(Allocator, std::to_address(Current), *In);
        }
        return Current;
    }

    void releaseAllElements() noexcept {
        if (Begin != nullptr) {
            destroyRange(Begin, End);
            deallocate(Begin, Capacity);
            Begin = End = Capacity = nullptr;
        }
    }

    size_type calNewCapacity(size_type Need) noexcept {
        size_type Max = max_size();
        if (Need > Max) [[unlikely]] {
            // TODO: 异常处理
        }
        size_type Current = capacity();
        if (Current == 0) {
            return Need;
        }
        size_type NewCapacity = (Current > Max / 2) ? Max : Current * 2;
        return NewCapacity < Need ? NewCapacity : Need;
    }

    // @brief 扩容到 NewCapacity，保留旧元素
    void reallocate(size_type NewCapacity) {
        pointer NewBegin = allocate(NewCapacity);
        pointer NewEnd   = NewBegin;

        auto Rollback = fail_guard([this, NewBegin, NewEnd, NewCapacity] {
            destroyRange(NewBegin, NewEnd);
            deallocate(NewBegin, NewCapacity);
        });

        for (pointer Current = NewBegin; Current != NewEnd; ++Current, ++NewEnd) {
            allocator_traits::destroy(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
        }
        destroyRange(NewBegin, NewEnd);
        deallocate(NewBegin, capacity());
        Begin    = NewBegin;
        End      = NewEnd;
        Capacity = NewBegin + NewCapacity;
    }

    // @brief 在某一个位置插入 N 个元素
    iterator insertNValueFill(size_type Idx, size_t N, value_type const& Value) {
        if (N == 0) [[unlikely]] {
            return iterator { Begin + Idx };
        }

        size_type Size = size();
        size_type NewSize = Size + N;

        if (NewSize > capacity()) {
            size_type NewCapacity = calNewCapacity(NewSize);
            pointer NewBegin = allocate(NewCapacity);
            pointer NewEnd   = NewBegin;

            auto Rollback = fail_guard([this, NewBegin, NewEnd, NewCapacity] {
                destroyRange(NewBegin, NewEnd);
                deallocate(NewBegin, NewCapacity);
            });

            for (pointer Current = NewBegin; Current != NewBegin; ++Current, ++NewEnd) {
                allocator_traits::construct(Allocator, std::to_address(Current), std::move_if_noexcept(*Current));
            }
            
            NewEnd = constructNValue(NewEnd, N, Value);
            for (pointer Current = NewBegin; Current != NewEnd; ++Current, ++NewEnd) {
                allocator_traits::construct(Allocator, std::to_address(Current), std::move_if_noexcept(*Current));
            }

            destroyRange(NewBegin, NewEnd);
            deallocate(NewBegin, capacity());
            Begin = NewBegin;
            End   = NewEnd;
            Capacity = NewBegin + NewCapacity;
            return iterator { Begin + Idx };
        }

        // 原地移动: [Idx, Size) 右移 [Idx + N, Size + N)
        for (size_type I = Size; I > Idx; --I) {
            pointer Src = Begin + (I - 1);
            pointer Dst = Src + N;

            if (Dst < End) {
                allocator_traits::destroy(Allocator, std::to_address(Dst));
            }

            allocator_traits::construct(Allocator, std::to_address(Src), std::move_if_noexcept(*Src));
        }

        // 清理 [Idx, min(Idx + N, Size)) 上的旧对象
        size_type DestroyEnd = (Idx + N < Size) ? (Idx + N) : Size;
        for (size_type I = Idx; I < DestroyEnd; ++I) {
            allocator_traits::destroy(Allocator, std::to_address(Begin + I));
        }

        constructNValue(Begin + Idx, N, Value);
        End = Begin + NewSize;
        return iterator { Begin + Idx };
    }

    template <typename IteratorType>
        requires std::input_iterator<IteratorType>
              && std::constructible_from<value_type, std::iter_reference_t<IteratorType>>
    iterator insertIteratorAt(size_type Idx, IteratorType First, IteratorType Last, size_type N) {
        if (N == 0) [[unlikely]] {
            return iterator { Begin + Idx };
        }

        size_type Size = size();
        size_type NewSize = Size + N;

        if (NewSize > capacity()) {
            size_type NewCapacity = calNewCapacity(NewSize);
            pointer NewBegin = allocate(NewCapacity);
            pointer NewEnd   = NewBegin;

            auto Rollback = fail_guard([this, NewBegin, NewEnd, NewCapacity] {
                destroyRange(NewBegin, NewEnd);
                deallocate(NewBegin, capacity());
            });

            for (pointer Current = Begin; Current != Begin + Idx; ++Current, ++NewEnd) {
                allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
            }
            for (IteratorType it = First; it != Last; ++it, ++NewEnd) {
                allocator_traits::construct(Allocator, std::to_address(NewEnd), *it);
            }
            for (pointer Current = Begin + Idx; Current != End; ++Current, ++NewEnd) {
                allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
            }

            destroyRange(NewBegin, NewEnd);
            deallocate(NewBegin, capacity());

            Begin    = NewBegin;
            End      = NewEnd;
            Capacity = NewBegin + NewCapacity;

            return iterator { Begin + Idx };
        }
        for (size_type I = Size; I > Idx; --I) {
            pointer Src = Begin + (I - 1);
            pointer Dst = Src + N;
            if (Dst < End) {
                allocator_traits::destroy(Allocator, std::to_address(Dst));
            }
            allocator_traits::construct(Allocator, std::to_address(Dst), std::move_if_noexcept(*Src));
        }
        size_type destroy_end = (Idx + N < Size) ? (Idx + N) : Size;
        for (size_type I = Idx; I < destroy_end; ++I) {
            allocator_traits::destroy(Allocator, std::to_address(Begin + I));
        }

        pointer Current = Begin + Idx;
        for (IteratorType IteratorType = First; IteratorType != Last; ++IteratorType, ++Current)
            allocator_traits::construct(Allocator, std::to_address(Current), *IteratorType);

        End = Begin + NewSize;
        return iterator{ Begin + Idx };
    }

    template <typename... Args>
    void growAndEmplace(Args... Params) {
        size_type NewCapacity = calNewCapacity(size() + 1);
        pointer NewBegin = allocate(NewCapacity);
        pointer NewEnd = NewBegin;

        {
            auto Rollback = fail_guard([this, NewBegin, NewEnd, NewCapacity] {
                destroyRange(NewBegin, NewEnd);
                deallocate(NewBegin, capacity());
            });

            for (pointer Current = Begin; Current != End; ++Current, ++NewEnd) {
                allocator_traits::construct(Allocator, std::to_address(NewEnd), std::move_if_noexcept(*Current));
            }
            allocator_traits::construct(Allocator, std::to_address(NewEnd), std::forward<Args>(Params)...);
            ++NewEnd;
        }
        destroyRange(NewBegin, NewEnd);
        deallocate(NewBegin, capacity());

        Begin    = NewBegin;
        End      = NewEnd;
        Capacity = NewBegin + NewCapacity;
    }
private:
    pointer                             Begin     = {nullptr};
    pointer                             End       = {nullptr};
    pointer                             Capacity  = {nullptr};
    [[no_unique_address]] AllocatorType Allocator = {};
};
}

#pragma once

#include <foundation/common.hpp>
#include <foundation/exception.hpp>
#include <algorithm>
#include <cassert>
#include <compare>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace pebble::foundation{
template<class T, usize N>
class inplace_vector {
public:
    using value_type             = T;
    using size_type              = usize;
    using difference_type        = ptrdiff_t;
    using reference              = T&;
    using const_reference        = const T&;
    using pointer                = T*;
    using const_pointer          = const T*;
    using iterator               = T*;
    using const_iterator         = const T*;
    using reverse_iterator       = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

private:
    // 匿名 union 使得在常量求值中也能正确初始化整个数组
    union {
        T Elements[N == 0 ? 1 : N];
    };
    size_type Size = 0;

    constexpr void initializeStorage() {
        if constexpr (N > 0) {
            if constexpr (std::is_trivially_default_constructible_v<T> && std::is_trivially_copyable_v<T>) {
                for (usize I = 0; I < N; ++I) {
                    Elements[I] = T();
                }
            } else {
                // 非平凡类型：不提前构造，留待插入时 placement new
            }
        }
    }

    static constexpr void ensureSize(size_type Number) {
        if (Number > N) {
            // TODO: 之后接入引擎异常机制
            throw std::bad_alloc();
        }
    }

public:
    // ==================== 构造 ====================

    constexpr inplace_vector() noexcept {
        initializeStorage();
    }

    constexpr explicit inplace_vector(size_type Number) {
        ensureSize(Number);
        initializeStorage();
        for (size_type I = 0; I < Number; ++I)
            ::new (static_cast<void*>(Elements + I)) T();
        Size = Number;
    }

    constexpr inplace_vector(size_type Number, const T& value) {
        ensureSize(Number);
        initializeStorage();
        for (size_type I = 0; I < Number; ++I)
            ::new (static_cast<void*>(Elements + I)) T(value);
        Size = Number;
    }

    template<class InputIt>
    constexpr inplace_vector(InputIt First, InputIt Last) {
        initializeStorage();
        for (; First != Last; ++First) {
            ensureSize(Size + 1);
            ::new (static_cast<void*>(Elements + Size)) T(*First);
            ++Size;
        }
    }

    constexpr inplace_vector(std::initializer_list<T> IL) {
        initializeStorage();
        for (const T& X : IL) {
            ensureSize(Size + 1);
            ::new (static_cast<void*>(Elements + Size)) T(X);
            ++Size;
        }
    }

    // C++23 range 构造
    template<std::ranges::input_range R>
        requires std::convertible_to<std::ranges::range_reference_t<R>, T>
    constexpr inplace_vector(std::from_range_t, R&& rg) {
        initializeStorage();
        for (auto&& X : rg) {
            ensureSize(Size + 1);
            ::new (static_cast<void*>(Elements + Size)) T(std::forward<decltype(X)>(X));
            ++Size;
        }
    }

    // 拷贝构造
    constexpr inplace_vector(const inplace_vector& Other) {
        initializeStorage();
        for (size_type I = 0; I < Other.Size; ++I) {
            // TODO: 接入外部内存分配器
            ::new (static_cast<void*>(Elements + I)) T(Other.Elements[I]);
        }
        Size = Other.Size;
    }

    // 移动构造
    constexpr inplace_vector(inplace_vector&& Other)
        noexcept(std::is_nothrow_move_constructible_v<T>) {
        initializeStorage();
        for (size_type I = 0; I < Other.Size; ++I) {
            // TODO: 接入外部内存分配器
            ::new (static_cast<void*>(Elements + I)) T(std::move(Other.Elements[I]));
        }
        Size = Other.Size;
        Other.Size = 0;
    }

    // 析构
    constexpr ~inplace_vector() {
        clear();
    }

    // ==================== 赋值 ====================

    constexpr inplace_vector& operator=(const inplace_vector& Other) {
        if (this != &Other) {
            clear();
            for (size_type I = 0; I < Other.Size; ++I) {
                // TODO: 接入外部内存分配器
                ::new (static_cast<void*>(Elements + I)) T(Other.Elements[I]);
            }
            Size = Other.Size;
        }
        return *this;
    }

    constexpr inplace_vector& operator=(inplace_vector&& Other)
        noexcept(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>) {
        if (this != &Other) {
            clear();
            for (size_type I = 0; I < Other.Size; ++I) {
                // TODO: 接入外部内存分配器
                ::new (static_cast<void*>(Elements + I)) T(std::move(Other.Elements[I]));
            }
            Size = Other.Size;
            Other.Size = 0;
        }
        return *this;
    }

    constexpr inplace_vector& operator=(std::initializer_list<T> IL) {
        clear();
        for (const T& X : IL) {
            ensureSize(Size + 1);
            // TODO: 接入外部内存分配器
            ::new (static_cast<void*>(Elements + Size)) T(X);
            ++Size;
        }
        return *this;
    }

    // ==================== 容量 ====================

    [[nodiscard]] constexpr bool empty() const noexcept { return Size == 0; }
    constexpr size_type size() const noexcept { return Size; }
    static constexpr size_type capacity() noexcept { return N; }
    static constexpr size_type max_size() noexcept { return N; }

    // ==================== 元素访问 ====================

    constexpr reference operator[](size_type Number) { return Elements[Number]; }
    constexpr const_reference operator[](size_type Number) const { return Elements[Number]; }

    constexpr reference at(size_type Number) {
        if (Number >= Size) throw std::out_of_range("inplace_vector::at");
        return Elements[Number];
    }
    constexpr const_reference at(size_type Number) const {
        if (Number >= Size) throw std::out_of_range("inplace_vector::at");
        return Elements[Number];
    }

    constexpr reference front() { return Elements[0]; }
    constexpr const_reference front() const { return Elements[0]; }
    constexpr reference back() { return Elements[Size - 1]; }
    constexpr const_reference back() const { return Elements[Size - 1]; }

    constexpr T* data() noexcept { return Elements; }
    constexpr const T* data() const noexcept { return Elements; }

    constexpr iterator begin() noexcept { return Elements; }
    constexpr const_iterator begin() const noexcept { return Elements; }
    constexpr const_iterator cbegin() const noexcept { return Elements; }

    constexpr iterator end() noexcept { return Elements + Size; }
    constexpr const_iterator end() const noexcept { return Elements + Size; }
    constexpr const_iterator cend() const noexcept { return Elements + Size; }

    constexpr reverse_iterator rbegin() noexcept { return reverse_iterator(end()); }
    constexpr const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator(end()); }
    constexpr reverse_iterator rend() noexcept { return reverse_iterator(begin()); }
    constexpr const_reverse_iterator rend() const noexcept { return const_reverse_iterator(begin()); }

    constexpr void clear() noexcept {
        for (size_type I = Size; I > 0; --I) {
            // TODO: 使用外部内存分配器 traits 提供的 destroy
            Elements[I - 1].~T();
        }
        Size = 0;
    }

    // 不可恢复的 push：容量不足时抛 bad_alloc
    constexpr reference push(const T& X) {
        ensureSize(Size + 1);
        // TODO: 接入外部内存分配器
        ::new (static_cast<void*>(Elements + Size)) T(X);
        return Elements[Size++];
    }

    constexpr reference push(T&& X) {
        ensureSize(Size + 1);
        // TODO: 接入外部内存分配器
        ::new (static_cast<void*>(Elements + Size)) T(std::move(X));
        return Elements[Size++];
    }

    template<class... Args>
    constexpr reference emplace(Args&&... args) {
        ensureSize(Size + 1);
        // TODO: 接入外部内存分配器
        ::new (static_cast<void*>(Elements + Size)) T(std::forward<Args>(args)...);
        return Elements[Size++];
    }

    // 可恢复的 try_*：容量不足时返回 nullptr，不抛异常
    constexpr T* tryPush(const T& X) {
        if (Size == N) return nullptr;
        ::new (static_cast<void*>(Elements + Size)) T(X);
        return &Elements[Size++];
    }

    constexpr T* tryPush(T&& X) {
        if (Size == N) return nullptr;
        ::new (static_cast<void*>(Elements + Size)) T(std::move(X));
        return &Elements[Size++];
    }

    template<class... Args>
    constexpr T* tryEmplace(Args&&... args) {
        if (Size == N) {
            return nullptr;
        }
        ::new (static_cast<void*>(Elements + Size)) T(std::forward<Args>(args)...);
        return &Elements[Size++];
    }

    // 前置条件 size() < capacity()，违反为未定义行为
    constexpr reference pushWithoutChecking(const T& X) {
        assert(Size < N);
        // TODO:
        ::new (static_cast<void*>(Elements + Size)) T(X);
        return Elements[Size++];
    }

    constexpr reference pushWithoutChecking(T&& X) {
        assert(Size < N);
        // TODO:
        ::new (static_cast<void*>(Elements + Size)) T(std::move(X));
        return Elements[Size++];
    }

    template<class... Args>
    constexpr reference unchecked_emplace_back(Args&&... args) {
        assert(Size < N);
        // TODO:
        ::new (static_cast<void*>(Elements + Size)) T(std::forward<Args>(args)...);
        return Elements[Size++];
    }

    constexpr void pop_back() {
        assert(Size > 0);
        // TODO:
        Elements[--Size].~T();
    }

    // emplace / insert / erase
    template<class... Args>
    constexpr iterator emplace(const_iterator Position, Args&&... args) {
        size_type Idx = static_cast<size_type>(Position - Elements);
        ensureSize(Size + 1);
        // 从后往前移动元素
        for (size_type I = Size; I > Idx; --I) {
            // TODO:
            ::new (static_cast<void*>(Elements + I)) T(std::move(Elements[I - 1]));
            Elements[I - 1].~T();
        }
        // TODO:
        ::new (static_cast<void*>(Elements + Idx)) T(std::forward<Args>(args)...);
        ++Size;
        return Elements + Idx;
    }

    constexpr iterator insert(const_iterator Position, const T& X) {
        return emplace(Position, X);
    }
    constexpr iterator insert(const_iterator Position, T&& X) {
        return emplace(Position, std::move(X));
    }

    constexpr iterator insert(const_iterator Position, size_type Number, const T& X) {
        size_type Idx = static_cast<size_type>(Position - Elements);
        ensureSize(Size + Number);
        // 先移动尾部
        for (size_type I = Size; I > Idx; --I) {
            // TODO:
            ::new (static_cast<void*>(Elements + I + Number - 1)) T(std::move(Elements[I - 1]));
            Elements[I - 1].~T();
        }
        // 在 Idx 处构造 Number 个 X
        for (size_type J = 0; J < Number; ++J) {
            // TODO:
            ::new (static_cast<void*>(Elements + Idx + J)) T(X);
        }
            
        Size += Number;
        return Elements + Idx;
    }

    template<class InputIt>
    constexpr iterator insert(const_iterator Position, InputIt First, InputIt Last) {
        size_type Idx = static_cast<size_type>(Position - Elements);
        size_type Number = static_cast<size_type>(std::distance(First, Last));
        ensureSize(Size + Number);
        for (size_type I = Size; I > Idx; --I) {
            ::new (static_cast<void*>(Elements + I + Number - 1)) T(std::move(Elements[I - 1]));
            Elements[I - 1].~T();
        }
        size_type J = 0;
        for (; First != Last; ++First, ++J)
            ::new (static_cast<void*>(Elements + Idx + J)) T(*First);
        Size += Number;
        return Elements + Idx;
    }

    constexpr iterator erase(const_iterator Position) {
        size_type Idx = static_cast<size_type>(Position - Elements);
        for (size_type I = Idx; I + 1 < Size; ++I) {
            // TODO:
            Elements[I].~T();
            ::new (static_cast<void*>(Elements + I)) T(std::move(Elements[I + 1]));
        }
        Elements[--Size].~T();
        return Elements + Idx;
    }

    constexpr iterator erase(const_iterator First, const_iterator Last) {
        size_type F = static_cast<size_type>(First - Elements);
        size_type L = static_cast<size_type>(Last - Elements);
        size_type Number = L - F;
        for (size_type I = F; I + Number < Size; ++I) {
            Elements[I].~T();
            ::new (static_cast<void*>(Elements + I)) T(std::move(Elements[I + Number]));
        }
        for (size_type I = Size - Number; I < Size; ++I) {
            // TODO
            Elements[I].~T();
        }
        Size -= Number;
        return Elements + F;
    }

    constexpr void swap(inplace_vector& Other)
        noexcept(std::is_nothrow_swappable_v<T> && std::is_nothrow_move_constructible_v<T>) {
        if constexpr (N == 0) return;
        size_type MinSize = std::min(Size, Other.Size);
        for (size_type I = 0; I < MinSize; ++I) {
            std::swap(Elements[I], Other.Elements[I]);
        }
        if (Size > Other.Size) {
            for (size_type I = MinSize; I < Size; ++I) {
                // TODO:
                ::new (static_cast<void*>(Other.Elements + I)) T(std::move(Elements[I]));
                Elements[I].~T();
            }
        } else if (Other.Size > Size) {
            for (size_type I = MinSize; I < Other.Size; ++I) {
                // TODO:
                ::new (static_cast<void*>(Elements + I)) T(std::move(Other.Elements[I]));
                Other.Elements[I].~T();
            }
        }
        std::swap(Size, Other.Size);
    }

    friend constexpr bool operator==(const inplace_vector& X, const inplace_vector& Y)
        requires std::equality_comparable<T> {
        return std::equal(X.begin(), X.end(), Y.begin(), Y.end());
    }

    friend constexpr auto operator<=>(const inplace_vector& X, const inplace_vector& Y)
        requires std::three_way_comparable<T> {
        return std::lexicographical_compare_three_way(
            X.begin(), X.end(), Y.begin(), Y.end());
    }
};

template<class T, usize N>
constexpr void swap(inplace_vector<T, N>& X, inplace_vector<T, N>& Y)
    noexcept(noexcept(X.swap(Y))) {
    X.swap(Y);
}

template<class T, usize N, class U = T>
constexpr typename inplace_vector<T, N>::size_type
erase(inplace_vector<T, N>& C, const U& Value) {
    auto Iter = std::remove(C.begin(), C.end(), Value);
    auto R = C.end() - Iter;
    C.erase(Iter, C.end());
    return static_cast<typename inplace_vector<T, N>::size_type>(R);
}

template<class T, usize N, class Pred>
constexpr typename inplace_vector<T, N>::size_type
erase_if(inplace_vector<T, N>& C, Pred PredFn) {
    auto Iter = std::remove_if(C.begin(), C.end(), PredFn);
    auto R = C.end() - Iter;
    C.erase(Iter, C.end());
    return static_cast<typename inplace_vector<T, N>::size_type>(R);
}
}
//
// std_allocator.hpp — STL 容器分配器适配器(C++20 concept 约束)
//
// 带状态分配器: 每个实例指向一个具体 allocator(可指名用哪个堆/策略)。
// is_always_equal=false 保持跨实例语义独立; allocate_at_least(C++23)
// 经 usableSize 报告真实容量, 省去容器多轮 realloc+拷贝。
//

#pragma once

#include <limits>
#include <new>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/facade/heap.hpp>

namespace pebble::foundation::memory {

template<class Ty, allocator Alloc>
class std_allocator {
public:
    using value_type = Ty;
    using is_always_equal = std::false_type;

    template<class U2>
    struct rebind { using other = std_allocator<U2, Alloc>; };

    std_allocator() noexcept : Allocator(&Alloc::instance()) {}
    explicit std_allocator(Alloc* Allocator) noexcept : Allocator(Allocator) {}

    template<class U2>
    std_allocator(std_allocator<U2, Alloc> const& Other) noexcept : Allocator(Other.Allocator) {}

    [[nodiscard]] Ty* allocate(usize Count) {
        if (Count > std::numeric_limits<usize>::max() / sizeof(Ty)) [[unlikely]] raiseBadAlloc();
        void* Ptr = Allocator->allocate((Count ? Count : 1) * sizeof(Ty), alignof(Ty));
        if (!Ptr) raiseBadAlloc();
        return static_cast<Ty*>(Ptr);
    }

    // C++23: 一次分配并报告实际可用容量
    [[nodiscard]] std::allocation_result<Ty*, usize> allocate_at_least(usize Count) {
        if (Count > std::numeric_limits<usize>::max() / sizeof(Ty)) [[unlikely]] raiseBadAlloc();
        usize const Request = (Count ? Count : 1) * sizeof(Ty);
        void* Ptr = Allocator->allocate(Request, alignof(Ty));
        if (!Ptr) raiseBadAlloc();
        usize const Usable = Allocator->usableSize(Ptr);
        return {static_cast<Ty*>(Ptr), Usable >= sizeof(Ty) ? Usable / sizeof(Ty) : (Count ? Count : 1)};
    }

    void deallocate(Ty* Ptr, usize Count) noexcept {
        Allocator->deallocate(Ptr, (Count ? Count : 1) * sizeof(Ty), alignof(Ty));
    }

    [[nodiscard]] bool operator==(std_allocator const& Other) const noexcept {
        return Allocator == Other.Allocator;
    }

    [[nodiscard]] Alloc* getAllocator() const noexcept { return Allocator; }

private:
    // 友元的模板形参表必须与主模板一致(第二个形参同样带 allocator 约束);
    // 访问器已更名为 getAllocator, 避免成员名遮蔽同名 concept。
    template<class, allocator> friend class std_allocator;
    Alloc* Allocator{};
};

/** @brief 默认堆适配器: std::vector<Ty, pebble::foundation::memory::default_allocator<Ty>> */
template<class Ty>
using default_allocator = std_allocator<Ty, heap>;

} // namespace pebble::foundation::memory

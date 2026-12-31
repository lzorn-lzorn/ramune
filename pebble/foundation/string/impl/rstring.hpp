#pragma once

#include <atomic>

#include <foundation/exception.hpp>
#include <foundation/common.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::impl{
// 整块对齐: COW 控制块指针低 6 位恒 0
constexpr usize COWBlockAlignment = 64;

struct unique_ownership {};
struct thread_safe_ref_count {};
struct signal_thread_ref_count {};

struct heap_policy {};
struct stack_policy {};
struct inline_policy {};

template <typename RefCountMode>
struct ref_count_traits;

template <>
struct ref_count_traits<thread_safe_ref_count> {
    using type = std::atomic<usize>;
    static usize load(const type& Value) noexcept {
        return Value.load(std::memory_order_relaxed);
    }
    static void store(type& Value, usize N) noexcept {
        Value.store(N, std::memory_order_relaxed);
    }
    static usize inc(type& Value) noexcept {
        return Value.fetch_add(1, std::memory_order_relaxed);
    }
    static usize dec(type& Value) noexcept {
        return Value.fetch_sub(1, std::memory_order_acq_rel);
    }
};

template <>
struct ref_count_traits<signal_thread_ref_count> {
    using type = usize;
    static usize load(const type& Value) noexcept { return Value; }
    static void store(type& Value, usize N) noexcept { Value = N; }
    static usize inc(type& Value) noexcept { return Value++; }
    static usize dec(type& Value) noexcept { return Value--; }
};

template <typename CharTy, typename RefCountMode>
struct cow_block {
    using rc_traits = ref_count_traits<RefCountMode>;
    using rc_type   = typename rc_traits::type;

    rc_type ReferenceCount;;
    usize Size;
    usize Capacity;
    alignas(CharTy) CharTy Data[1];   // 柔性数组近似：data[0] 只是占位
};

template <typename CharTy, typename RefCountMode>
constexpr CharTy* getBlockData(cow_block<CharTy, RefCountMode>* B) noexcept {
    return B->data;
}

template <typename CharTy, typename RefCountMode>
constexpr CharTy const* getBlockData(cow_block<CharTy, RefCountMode> const* B) noexcept {
    return B->data;
}

template <typename CharTy, typename RefCountMode, typename AllocType>
cow_block<CharTy, RefCountMode>* allocateCowBlock(usize Capacity) {
    using allocator_traits = std::allocator_traits<AllocType>;
    using block_type       = cow_block<CharTy, RefCountMode>;
    using rc_traits        = ref_count_traits<RefCountMode>;
    using rc_type          = typename rc_traits::type;

    // sizeof(block_type) 已包含 data[1] 这 1 个字符的空间
    size_t Total = sizeof(block_type);
    if (Capacity > 1) {
        Total += (Capacity - 1) * sizeof(CharTy);
    }

    void* Mem = allocator_traits::allocate(Total, std::align_val_t{COWBlockAlignment});
    auto* Block = reinterpret_cast<block_type*>(Mem);

    // placement-new 引用计数（atomic / usize 都支持 constexpr 值初始化）
    new (&Block->ref_count) rc_type(1);
    Block->Size     = 0;
    Block->Capacity = Capacity;
    return Block;
}

template <typename CharTy, typename RefCountMode, typename AllocType>
void deallocateCowBlock(cow_block<CharTy, RefCountMode>* B) noexcept {
    using allocator_traits = std::allocator_traits<AllocType>;
    if (!B) [[unlikely]] {
        return;
    }
    allocator_traits::deallocate(static_cast<void*>(B), std::align_val_t{COWBlockAlignment});
}


template <typename CharTy, typename CowPolicy, typename StoragePolicy>
class basic_string {

public:

};
}
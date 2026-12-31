//
// basics.hpp — 自包含基础工具(不依赖引擎, 仅标准库)
//
//   * 对齐/2 的幂/缓存行/让出/分支提示
//   * spin_lock(TTAS + 指数退避, 缓存行对齐)
//   * 进程随机盐与空闲链指针混淆(编译期可选)
//   * 内部元数据统一经 std::malloc 直取: 即使全局 new 被本模块替换也绝不自递归
//

#pragma once

#include <atomic>
#include <bit>
#include <cassert>
#include <cstdlib>
#include <new>
#include <random>

#include <foundation/type.hpp>

#include <foundation/memory/core/build.hpp>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#   include <intrin.h>
#elif (defined(__i386__) || defined(__x86_64__))
#   include <immintrin.h>
#elif defined(__aarch64__) || defined(__arm__)
#   include <arm_acle.h>
#endif

namespace pebble::foundation::memory {

inline constexpr usize CacheLineSize = 64;

[[nodiscard]] constexpr bool isPowerOfTwo(usize V) noexcept { return V != 0 && (V & (V - 1)) == 0; }

[[nodiscard]] constexpr usize alignUp(usize V, usize A) noexcept {
    assert(isPowerOfTwo(A));
    return (V + A - 1) & ~(A - 1);
}

[[nodiscard]] constexpr usize alignDown(usize V, usize A) noexcept {
    assert(isPowerOfTwo(A));
    return V & ~(A - 1);
}

inline void cpuRelax() noexcept {
#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
    _mm_pause();
#elif (defined(__i386__) || defined(__x86_64__))
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __yield();
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

// 分支提示使用 C++20 标准属性 [[likely]] / [[unlikely]], 不再定义宏。
#if defined(_MSC_VER)
#   define PEBBLE_FORCE_INLINE __forceinline
#else
#   define PEBBLE_FORCE_INLINE inline __attribute__((always_inline))
#endif

// ---------------------------------------------------------------------------
// spin_lock — TTAS + 指数退避; 短临界区专用(桶/分片/注册表)
// ---------------------------------------------------------------------------
struct alignas(CacheLineSize) spin_lock {
    spin_lock() = default;
    spin_lock(spin_lock const&)            = delete;
    spin_lock& operator=(spin_lock const&) = delete;

    // const 可锁定(mutable 标志): 允许只读接口(快照/查询)内部加锁
    void lock() const noexcept {
        if (!Flag.test_and_set(std::memory_order_acquire)) return;
        u32 Spins = 4;
        for (;;) {
            while (Flag.test(std::memory_order_relaxed)) {
                for (u32 Index = 0; Index < Spins; ++Index) cpuRelax();
                if (Spins < 1024) Spins <<= 1;
            }
            if (!Flag.test_and_set(std::memory_order_acquire)) return;
        }
    }
    void unlock() const noexcept { Flag.clear(std::memory_order_release); }
    [[nodiscard]] bool tryLock() const noexcept { return !Flag.test_and_set(std::memory_order_acquire); }

private:
    mutable std::atomic_flag Flag{};
};

// ---------------------------------------------------------------------------
// 进程随机盐(惰性一次初始化): 守卫 canary / 投毒 / 空闲链编码的派生根
// ---------------------------------------------------------------------------
[[nodiscard]] inline u64 getProcessSalt() noexcept {
    static u64 const Salt = [] {
        u64 X = 0x9E3779B97F4A7C15ull;
        try {
            std::random_device Rd;
            X ^= (u64(Rd()) << 32) ^ u64(Rd());
        } catch (...) {
            // 熵源不可用: 保底基值, 仍与 ASLR/时钟混合
        }
        X ^= reinterpret_cast<u64>(&X) * 0x9E3779B97F4A7C15ull;
        return X | 1;
    }();
    return Salt;
}

// 与槽地址绑定的混淆键(XOR 对合: 同一函数即编码即解码)
[[nodiscard]] inline u64 linkMix(void const* Slot) noexcept {
    return getProcessSalt() ^ ((reinterpret_cast<u64>(Slot) >> 4) * 0x9E3779B97F4A7C15ull);
}

[[nodiscard]] PEBBLE_FORCE_INLINE void* protectLink(void const* Slot, void* Value) noexcept {
    if constexpr (FreelistProtectionEnabled)
        return reinterpret_cast<void*>(reinterpret_cast<u64>(Value) ^ linkMix(Slot));
    return Value;
}

// ---------------------------------------------------------------------------
// 内部元数据分配: 直接 std::malloc(绝不经过可被替换的 operator new)
// ---------------------------------------------------------------------------
[[nodiscard]] inline void* allocateMetadata(usize Bytes) noexcept { return std::malloc(Bytes); }
inline void freeMetadata(void* Ptr) noexcept { std::free(Ptr); }

[[noreturn]] inline void raiseBadAlloc() {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
    throw std::bad_alloc();
#else
    std::abort();
#endif
}

} // namespace pebble::foundation::memory

//
// guard.hpp — 编译期可选内存保护(守卫头 + canary + 前后守卫 + 释放投毒)
//
// 开关 NEWMEM_ENABLE_GUARDS。开启时 guarded_strategy 包裹任意 alloc_strategy:
// 布局 [pad][Header 32B][FrontGuard 16B][User][BackGuard 16B] ——
// 越界写/二次释放/AllocId 篡改在释放时被逐字节检出;
// 关闭时是零开销的纯别名(不产生任何中间层)。
//

#pragma once

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>

#include <foundation/type.hpp>

#include <foundation/memory/core/build.hpp>
#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/strategy.hpp>

#if NEWMEM_ENABLE_GUARDS

namespace pebble::foundation::memory {

struct guard_header {
    u32 Magic{};
    u32 Size{};        // 用户请求字节
    u32 Align{};
    u32 UserOffset{};  // User - Base(还原内部指针用)
    u64 Canary{};
    u64 AllocId{};
};

template<alloc_strategy InnerStrategy>
class guarded_strategy {
    static constexpr u32   Magic        = 0x4D454D47u;  // "GMEM"
    static constexpr usize HeaderSize   = sizeof(guard_header);  // 32
    static constexpr usize GuardBytes   = 16;
    static constexpr u8    FreshPattern = 0xCD;
    static constexpr u8    FreePattern  = 0xDD;

public:
    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& Hints) {
        // 布局 [pad][Header 32B][FrontGuard 16B][User][BackGuard 16B]
        // Header/FrontGuard 固定紧贴用户指针前 48B(与 Align 无关):
        // 释放侧 getHeader = Ptr - 48 对所有对齐值一致; pad 在块首吸收超对齐。
        usize const HeaderOffset = alignUp(HeaderSize + GuardBytes, Align);
        usize const Total        = HeaderOffset + Size + GuardBytes;

        void* Base = Inner.allocate(Total, Align, Hints);
        if (!Base) return nullptr;

        auto* User   = static_cast<std::byte*>(Base) + HeaderOffset;
        auto* Header = reinterpret_cast<guard_header*>(User - HeaderSize - GuardBytes);

        u64 const AllocId = GAllocId.fetch_add(1, std::memory_order_relaxed) + 1;
        u64 const Canary  = getCanary(AllocId, Size);

        Header->Magic      = Magic;
        Header->Size       = static_cast<u32>(Size);
        Header->Align      = static_cast<u32>(Align);
        Header->UserOffset = static_cast<u32>(HeaderOffset);
        Header->Canary     = Canary;
        Header->AllocId    = AllocId;

        fillGuard(User - GuardBytes, Canary);  // front(紧贴用户前 16B)
        fillGuard(User + Size, Canary);        // back
        std::memset(User, FreshPattern, Size);  // 未初始化投毒
        return User;
    }

    void deallocate(void* Ptr, usize Size, usize Align) noexcept {
        if (!Ptr) return;
        auto* User   = static_cast<std::byte*>(Ptr);
        auto* Header = reinterpret_cast<guard_header*>(User - HeaderSize - GuardBytes);

        if (Header->Magic != Magic) {
            reportCorruption(Ptr, Size, "bad header magic (double free / stray pointer)");
            return;  // 不二次入链
        }
        if (Size != 0 && Size != Header->Size) {
            reportCorruption(Ptr, Size, "size mismatch vs recorded");
        }
        if (!isGuardIntact(User - GuardBytes, Header->Canary) ||
            !isGuardIntact(User + Header->Size, Header->Canary)) {
            reportCorruption(Ptr, Size, "guard bytes corrupted (overflow write)");
        }
        if (Header->Canary != getCanary(Header->AllocId, Header->Size)) {
            reportCorruption(Ptr, Size, "canary mismatch (header tampered)");
        }

        // 投毒后按记录尺寸归还(不信任调用方); 先清魔数, 否则块未被复用前
        // 二次释放会再次通过全部校验(大对象直通路径上无自由链覆盖块首)。
        std::memset(User, FreePattern, Header->Size);
        Header->Magic = 0;
        usize const Total = usize(Header->UserOffset) + Header->Size + GuardBytes;
        Inner.deallocate(User - Header->UserOffset, Total, Align);
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept {
        guard_header const* Header = getHeader(Ptr);
        if (!Header || Header->Magic != Magic) return 0;
        return Header->Size;
    }

    [[nodiscard]] bool isOwnerOf(void* Ptr) const noexcept {
        guard_header const* Header = getHeader(Ptr);
        if (!Header || Header->Magic != Magic) return false;
        return Inner.isOwnerOf(static_cast<void*>(
            static_cast<std::byte*>(Ptr) - Header->UserOffset));
    }

    void reset() noexcept {
        if constexpr (resettable<InnerStrategy>) Inner.reset();
    }

    [[nodiscard]] InnerStrategy& raw() noexcept { return Inner; }

private:
    [[nodiscard]] static guard_header const* getHeader(void* Ptr) noexcept {
        if (!Ptr) return nullptr;
        return reinterpret_cast<guard_header const*>(
            static_cast<std::byte const*>(Ptr) - HeaderSize - GuardBytes);
    }

    [[nodiscard]] static u64 getCanary(u64 AllocId, usize Size) noexcept {
        u64 X = getProcessSalt() ^ (AllocId * 0x9E3779B97F4A7C15ull) ^ (Size * 0xBF58476D1CE4E5B9ull);
        X ^= X >> 30;
        X *= 0xBF58476D1CE4E5B9ull;
        X ^= X >> 27;
        X *= 0x94D049BB133111EBull;
        return X ^ (X >> 31);
    }

    static void fillGuard(std::byte* At, u64 Canary) noexcept {
        u64 A = Canary, B = ~Canary;
        std::memcpy(At, &A, sizeof(A));
        std::memcpy(At + sizeof(A), &B, sizeof(B));
    }

    [[nodiscard]] static bool isGuardIntact(std::byte const* At, u64 Canary) noexcept {
        u64 A{}, B{};
        std::memcpy(&A, At, sizeof(A));
        std::memcpy(&B, At + sizeof(A), sizeof(B));
        return A == Canary && B == ~Canary;
    }

    static void reportCorruption(void* Ptr, usize Size, char const* What) noexcept {
        std::fprintf(stderr, "[memory guard] corruption at %p (size %zu): %s\n", Ptr, Size, What);
        assert(false && "memory guard corruption");
    }

    InnerStrategy Inner{};
    inline static std::atomic<u64> GAllocId{0};
};

} // namespace pebble::foundation::memory

#else // !NEWMEM_ENABLE_GUARDS —— 零开销别名

namespace pebble::foundation::memory {
template<alloc_strategy InnerStrategy>
using guarded_strategy = InnerStrategy;
}

#endif

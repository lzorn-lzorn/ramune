//
// size_classes.hpp — size-class 静态表与 O(1) 查表(C++20 consteval)
//
// 与旧实现的类表一致(8B→256KB 共 56 级, 量子 8B), 但全部常量在编译期
// 由 consteval 生成 —— 无静态初始化顺序问题, 表数据驻留只读段。
//

#pragma once

#include <array>
#include <limits>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>

namespace pebble::foundation::memory {

inline constexpr std::array<u32, 56> SizeClasses = {
    8, 16, 24, 32, 40, 48, 56, 64,
    80, 96, 112, 128, 160, 192, 224, 256,
    320, 384, 448, 512, 640, 768, 896, 1024,
    1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096,
    5120, 6144, 7168, 8192, 10240, 12288, 14336, 16384,
    20480, 24576, 28672, 32768, 40960, 49152, 57344, 65536,
    81920, 98304, 114688, 131072, 163840, 196608, 229376, 262144,
};

inline constexpr usize NumClasses   = SizeClasses.size();
inline constexpr usize MaxSmallSize = SizeClasses.back();   // 256KB
inline constexpr usize ClassQuantum = 8;
inline constexpr u16   InvalidClass = std::numeric_limits<u16>::max();

// 小对象统一 16 字节对齐: 所有 align<=16 的请求都走线程局部快路径。
inline constexpr usize SmallAlign = 16;

inline constexpr usize ClassLookupCount = (MaxSmallSize / ClassQuantum) + 1;

// consteval: 尺寸 → class 索引的编译期查表(加载期即就绪, 无初始化顺序问题)
consteval std::array<u16, ClassLookupCount> makeSizeClassLookup() {
    std::array<u16, ClassLookupCount> Lookup{};
    u16 ClassIndex = 0;
    for (usize Bucket = 0; Bucket < Lookup.size(); ++Bucket) {
        usize const Size = Bucket * ClassQuantum;
        while (ClassIndex + 1 < NumClasses && SizeClasses[ClassIndex] < Size) {
            ++ClassIndex;
        }
        Lookup[Bucket] = ClassIndex;
    }
    return Lookup;
}

inline constexpr auto SizeClassLookup = makeSizeClassLookup();

[[nodiscard]] constexpr u16 resolveClassIndex(usize Size) noexcept {
    if (Size == 0 || Size > MaxSmallSize) [[unlikely]] {
        return InvalidClass;
    }
    usize const Bucket = (Size + ClassQuantum - 1) / ClassQuantum;
    return SizeClassLookup[Bucket];
}

[[nodiscard]] constexpr usize getClassSize(u16 ClassIndex) noexcept {
    if (ClassIndex >= NumClasses) [[unlikely]] {
        return 0;
    }
    return alignUp(static_cast<usize>(SizeClasses[ClassIndex]), SmallAlign);
}

} // namespace pebble::foundation::memory

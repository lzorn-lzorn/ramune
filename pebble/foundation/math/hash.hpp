#pragma once

#include <foundation/math/common.hpp>
#include <foundation/math/matrix.hpp>
#include <foundation/math/vec.hpp>
#include <foundation/string/BasicString.hpp>
#include <foundation/string/FixedString.hpp>
#include <foundation/string/StringView.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>



namespace pebble::foundation::hash{

// ===========================================================================
// xxHash64(seed 默认 0)
// ===========================================================================

constexpr u64 XxhPrime1 = 11400714785074694791ULL;
constexpr u64 XxhPrime2 = 14029467366897019727ULL;
constexpr u64 XxhPrime3 = 1609587929392839161ULL;
constexpr u64 XxhPrime4 = 9650029242287828579ULL;
constexpr u64 XxhPrime5 = 2870177450012600261ULL;

namespace impl{

constexpr u64 xxhRotateLeft(u64 Value, i32 Count) noexcept {
    return (Value << Count) | (Value >> (64 - Count));
}

/**
 * @brief 字节源抽象: 核心算法只依赖 size()/byteAt(Index);
 *        原始字节与多字节字符单元(char16_t/char32_t 按小端分解)共用同一实现。
 */
struct RawByteSource {
    const u8 *Data;
    usize ByteCount;

    constexpr usize size() const noexcept {
        return ByteCount;
    }

    constexpr u8 byteAt(usize Index) const noexcept {
        return Data[Index];
    }
};

template<typename CharType>
struct ViewByteSource {
    BasicStringView<CharType> View;

    constexpr usize size() const noexcept {
        return View.size() * sizeof(CharType);
    }

    constexpr u8 byteAt(usize Index) const noexcept {
        const auto Unit = static_cast<u32>(
            static_cast<std::make_unsigned_t<CharType> >(View.data()[Index / sizeof(CharType)]));
        return static_cast<u8>(Unit >> (8 * (Index % sizeof(CharType))));
    }
};

template<typename Source>
constexpr u64 xxhReadU64(const Source &Src, usize Index) noexcept {
    return static_cast<u64>(Src.byteAt(Index)) |
           (static_cast<u64>(Src.byteAt(Index + 1)) << 8) |
           (static_cast<u64>(Src.byteAt(Index + 2)) << 16) |
           (static_cast<u64>(Src.byteAt(Index + 3)) << 24) |
           (static_cast<u64>(Src.byteAt(Index + 4)) << 32) |
           (static_cast<u64>(Src.byteAt(Index + 5)) << 40) |
           (static_cast<u64>(Src.byteAt(Index + 6)) << 48) |
           (static_cast<u64>(Src.byteAt(Index + 7)) << 56);
}

template<typename Source>
constexpr u32 xxhReadU32(const Source &Src, usize Index) noexcept {
    return static_cast<u32>(Src.byteAt(Index)) |
           (static_cast<u32>(Src.byteAt(Index + 1)) << 8) |
           (static_cast<u32>(Src.byteAt(Index + 2)) << 16) |
           (static_cast<u32>(Src.byteAt(Index + 3)) << 24);
}

constexpr u64 xxhRound64(u64 Acc, u64 Input) noexcept {
    Acc += Input * XxhPrime2;
    Acc = xxhRotateLeft(Acc, 31);
    Acc *= XxhPrime1;
    return Acc;
}

constexpr u64 xxhMergeRound64(u64 Acc, u64 Value) noexcept {
    Value = xxhRound64(0, Value);
    Acc ^= Value;
    Acc = Acc * XxhPrime1 + XxhPrime4;
    return Acc;
}

template<typename Source>
constexpr u64 xxHash64Core(const Source &Src, u64 Seed) noexcept {
    const usize Length = Src.size();
    usize Index       = 0;
    u64 Hash;
    if (Length >= 32) {
        u64 V1 = Seed + XxhPrime1 + XxhPrime2;
        u64 V2 = Seed + XxhPrime2;
        u64 V3 = Seed;
        u64 V4 = Seed - XxhPrime1;
        const usize Limit = Length - 32;
        do {
            V1 = xxhRound64(V1, xxhReadU64(Src, Index));
            Index += 8;
            V2 = xxhRound64(V2, xxhReadU64(Src, Index));
            Index += 8;
            V3 = xxhRound64(V3, xxhReadU64(Src, Index));
            Index += 8;
            V4 = xxhRound64(V4, xxhReadU64(Src, Index));
            Index += 8;
        } while (Index <= Limit);
        Hash = xxhRotateLeft(V1, 1) + xxhRotateLeft(V2, 7) +
               xxhRotateLeft(V3, 12) + xxhRotateLeft(V4, 18);
        Hash = xxhMergeRound64(Hash, V1);
        Hash = xxhMergeRound64(Hash, V2);
        Hash = xxhMergeRound64(Hash, V3);
        Hash = xxhMergeRound64(Hash, V4);
    } else {
        Hash = Seed + XxhPrime5;
    }
    Hash += static_cast<u64>(Length);
    while (Index + 8 <= Length) {
        const u64 K = xxhRound64(0, xxhReadU64(Src, Index));
        Hash ^= K;
        Hash = xxhRotateLeft(Hash, 27) * XxhPrime1 + XxhPrime4;
        Index += 8;
    }
    if (Index + 4 <= Length) {
        Hash ^= static_cast<u64>(xxhReadU32(Src, Index)) * XxhPrime1;
        Hash = xxhRotateLeft(Hash, 23) * XxhPrime2 + XxhPrime3;
        Index += 4;
    }
    while (Index < Length) {
        Hash ^= static_cast<u64>(Src.byteAt(Index)) * XxhPrime5;
        Hash = xxhRotateLeft(Hash, 11) * XxhPrime1;
        ++Index;
    }
    Hash ^= Hash >> 33;
    Hash *= XxhPrime2;
    Hash ^= Hash >> 29;
    Hash *= XxhPrime3;
    Hash ^= Hash >> 32;
    return Hash;
}

} // namespace impl

/**
 * @brief xxHash64: 原始字节序列(seed 默认 0; Tag 的冻结 id 哈希)
 * @param Data 字节序列(const u8*; constexpr 可求值)
 * @param ByteCount 字节数
 * @param Seed 种子(0 = 无种子)
 * @return 64 位哈希
 */
constexpr u64 xxHash64(const u8 *Data, usize ByteCount, u64 Seed = 0) noexcept {
    return impl::xxHash64Core(impl::RawByteSource{Data, ByteCount}, Seed);
}

/**
 * @brief xxHash64: 原始字节序列的运行时便捷重载
 * @note const void* → u8* 的转换在 C++23 常量表达式中不被允许,
 *       故本重载非 constexpr; 常量求值场景请用 const u8* 或视图重载。
 */
inline u64 xxHash64(const void *Data, usize ByteCount, u64 Seed = 0) noexcept {
    return xxHash64(static_cast<const u8 *>(Data), ByteCount, Seed);
}

/**
 * @brief xxHash64: 字符串视图(多字节单元按小端分解 → 跨平台确定)
 * @param View 输入视图
 * @param Seed 种子(0 = 无种子)
 * @return 64 位哈希
 * @note 全部经单元值读取(char 亦不例外): 常量表达式中不允许对象指针类型互转
 *       (const char* → const u8*), 值路径保证 constexpr 可用。
 */
template<typename CharType>
constexpr u64 xxHash64(BasicStringView<CharType> View, u64 Seed = 0) noexcept {
    return impl::xxHash64Core(impl::ViewByteSource<CharType>{View}, Seed);
}

// ===========================================================================
// FNV-1a 64
// ===========================================================================

constexpr u64 FnvOffsetBasis64 = 14695981039346656037ULL;
constexpr u64 FnvPrime64       = 1099511628211ULL;

/**
 * @brief FNV-1a 64: 原始字节序列(const u8*; constexpr 可求值)
 * @param Data 字节序列
 * @param ByteCount 字节数
 * @return 64 位哈希(不混洗; 容器层会自行混洗)
 */
constexpr u64 fnv1a64(const u8 *Data, usize ByteCount) noexcept {
    u64 Value = FnvOffsetBasis64;
    for (const u8 B : std::span<const u8>(Data, ByteCount)) {
        Value ^= B;
        Value *= FnvPrime64;
    }
    return Value;
}

/**
 * @brief FNV-1a 64: 原始字节序列的运行时便捷重载
 */
inline u64 fnv1a64(const void *Data, usize ByteCount) noexcept {
    return fnv1a64(static_cast<const u8 *>(Data), ByteCount);
}

/**
 * @brief FNV-1a 64: 字符串视图(char 与原始字节版一致; 多字节单元按小端分解 → 跨平台确定)
 * @param View 输入视图
 * @return 64 位哈希
 * @note 全部经单元值读取(char 亦不例外): 常量表达式中不允许对象指针类型互转,
 *       值路径保证 constexpr 可用; char 负值(0x80..0xFF)经无符号化后取低 8 位,
 *       与 fnv1a64(const u8*, n) 的逐字节语义完全一致。
 */
template<typename CharType>
constexpr u64 fnv1a64(BasicStringView<CharType> View) noexcept {
    u64 Value = FnvOffsetBasis64;
    for (const CharType C : View) {
        const auto Unit = static_cast<u32>(static_cast<std::make_unsigned_t<CharType> >(C));
        Value ^= Unit & 0xFFu;
        Value *= FnvPrime64;
        if constexpr (sizeof(CharType) >= 2) {
            Value ^= (Unit >> 8) & 0xFFu;
            Value *= FnvPrime64;
        }
        if constexpr (sizeof(CharType) == 4) {
            Value ^= (Unit >> 16) & 0xFFu;
            Value *= FnvPrime64;
            Value ^= (Unit >> 24) & 0xFFu;
            Value *= FnvPrime64;
        }
    }
    return Value;
}

/**
 * @brief FNV-1a 64: ASCII 大小写折叠(仅 A-Z 折叠)
 * @param View 输入视图
 * @return 64 位哈希(与 equalsCaseInsensitive 语义配对)
 */
template<typename CharType>
u64 foldCaseAscii(BasicStringView<CharType> View) noexcept {
    u64 Value = FnvOffsetBasis64;
    for (const CharType C : View) {
        auto Unit = static_cast<u32>(static_cast<std::make_unsigned_t<CharType> >(C));
        if (Unit >= 'A' && Unit <= 'Z') {
            Unit += 32;
        }
        Value ^= Unit & 0xFFu;
        Value *= FnvPrime64;
        if constexpr (sizeof(CharType) >= 2) {
            Value ^= (Unit >> 8) & 0xFFu;
            Value *= FnvPrime64;
        }
        if constexpr (sizeof(CharType) == 4) {
            Value ^= (Unit >> 16) & 0xFFu;
            Value *= FnvPrime64;
            Value ^= (Unit >> 24) & 0xFFu;
            Value *= FnvPrime64;
        }
    }
    return Value;
}

// ===========================================================================
// 容器终结器(哈希表桶分布)
// ===========================================================================

/** @brief splitmix64 终结器: 扩散熵, 供 64 位平台哈希表使用 */
constexpr u64 splitmix64(u64 Value) noexcept {
    Value += 0x9e3779b97f4a7c15ULL;
    Value = (Value ^ (Value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    Value = (Value ^ (Value >> 27)) * 0x94d049bb133111ebULL;
    return Value ^ (Value >> 31);
}

/** @brief murmur3 fmix32 终结器: 扩散熵, 供 32 位平台哈希表使用 */
constexpr u32 fmix32(u32 Value) noexcept {
    Value ^= Value >> 16;
    Value *= 0x85ebca6bU;
    Value ^= Value >> 13;
    Value *= 0xc2b2ae35U;
    Value ^= Value >> 16;
    return Value;
}

/**
 * @brief 终结器入口: 按 sizeof(usize) 选择 64/32 位变体
 * @param Value 原始哈希(可能是弱哈希: 恒等、步进等)
 * @return 混洗后的哈希, 在 2 的幂桶数下仍能良好分布
 */
constexpr usize mixHash(usize Value) noexcept {
    if constexpr (sizeof(usize) == 8) {
        return static_cast<usize>(splitmix64(static_cast<u64>(Value)));
    }
    else {
        return static_cast<usize>(fmix32(static_cast<u32>(Value)));
    }
}

// ===========================================================================
// 透明哈希(异构查找)
// ===========================================================================

/**
 * @brief 透明哈希: 配合 std::equal_to<> 实现异构查找
 * @note 透明查找自 C++14 起为标准库特性, C++23 下恒生效。
 *       示例: std::unordered_map<String, T, hash::TransparentHash, std::equal_to<>>
 *       → 可直接以 StringView / const char* / std::string_view 查找, 零临时构造
 */
struct TransparentHash {
    using is_transparent = void;

    template<typename CharType>
    usize operator()(BasicStringView<CharType> View) const noexcept {
        return static_cast<usize>(fnv1a64(View));
    }

    usize operator()(const char *Str) const noexcept {
        return static_cast<usize>(fnv1a64(StringView(Str)));
    }

    template<typename CharType, typename CowPolicy, typename SsoPolicy>
    usize operator()(const BasicString<CharType, CowPolicy, SsoPolicy> &S) const noexcept {
        return static_cast<usize>(fnv1a64(S.view()));
    }

    template<usize N, typename CharType>
    usize operator()(const FixedString<N, CharType> &S) const noexcept {
        return static_cast<usize>(fnv1a64(S.view()));
    }

    // 标准库字符串类型(与工程外部代码/第三方库互操作)
    usize operator()(std::string_view S) const noexcept {
        return static_cast<usize>(fnv1a64(
            reinterpret_cast<const u8 *>(S.data()), S.size()));
    }

    usize operator()(const std::string &S) const noexcept {
        return operator()(std::string_view(S));
    }
};

// ===========================================================================
// 数值向量 / 矩阵哈希(网格键、体素坐标、无序容器键)
// ===========================================================================

/**
 * @brief 浮点分量的规范化位模式: -0 与 +0 同哈希, NaN 归一为固定哨兵
 */
[[nodiscard]] constexpr u64 hashFloatBits(float Value) noexcept {
    u32 Bits = std::bit_cast<u32>(Value);
    if ((Bits & 0x7FFFFFFFu) == 0) {
        Bits = 0;                       // ±0 → +0
    } else if ((Bits & 0x7F800000u) == 0x7F800000u && (Bits & 0x7FFFFFu) != 0) {
        Bits = 0x7FC00000u;             // NaN → 规范静默 NaN
    }
    return static_cast<u64>(Bits);
}

/**
 * @brief 数值分量规范化位模式(整型直通, 浮点走规范化)
 */
template<typename Ty>
[[nodiscard]] constexpr u64 hashComponentBits(Ty Value) noexcept {
    if constexpr (std::floating_point<Ty>) {
        return hashFloatBits(static_cast<float>(Value));
    } else {
        return static_cast<u64>(Value);
    }
}

/**
 * @brief 向量哈希: FNV-1a 逐分量 + mixHash 终结(2 的幂桶数下分布良好)
 */
template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr usize hashVec(const vec<Ty, Dimensions> &Value) noexcept {
    u64 HashValue = FnvOffsetBasis64;
    for (usize Index = 0; Index < Dimensions; ++Index) {
        u64 const Bits = hashComponentBits(Value[Index]);
        HashValue ^= static_cast<u8>(Bits);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 8);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 16);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 24);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 32);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 40);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 48);
        HashValue *= FnvPrime64;
        HashValue ^= static_cast<u8>(Bits >> 56);
        HashValue *= FnvPrime64;
    }
    return mixHash(static_cast<usize>(HashValue));
}

/**
 * @brief 矩阵哈希(按行优先元素序, 与向量同构)
 */
template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr usize hashMatrix(const matrix<Ty, Rows, Columns> &Value) noexcept {
    u64 HashValue = FnvOffsetBasis64;
    for (usize Row = 0; Row < Rows; ++Row) {
        for (usize Column = 0; Column < Columns; ++Column) {
            u64 const Bits = hashComponentBits(Value[Row][Column]);
            for (i32 Shift = 0; Shift < 64; Shift += 8) {
                HashValue ^= static_cast<u8>(Bits >> Shift);
                HashValue *= FnvPrime64;
            }
        }
    }
    return mixHash(static_cast<usize>(HashValue));
}

} // namespace pebble::foundation::hash


namespace std{
/** @brief std::hash 特化: 视图(异构容器键的入口) */
template<typename CharType>
struct hash<BasicStringView<CharType> > {
    usize operator()(BasicStringView<CharType> View) const noexcept {
        return static_cast<usize>(hash::fnv1a64(View));
    }
};

/** @brief std::hash 特化: 拥有字符串 */
template<typename CharType, typename CowPolicy, typename SsoPolicy>
struct hash<BasicString<CharType, CowPolicy, SsoPolicy> > {
    usize operator()(
        const BasicString<CharType, CowPolicy, SsoPolicy> &S) const noexcept {
        return static_cast<usize>(pebble::foundation::hash::fnv1a64(S.view()));
    }
};

/** @brief std::hash 特化: 定长字符串 */
template<usize N, typename CharType>
struct hash<FixedString<N, CharType> > {
    usize operator()(const FixedString<N, CharType> &S) const noexcept {
        return static_cast<usize>(pebble::foundation::hash::fnv1a64(S.view()));
    }
};

/** @brief std::hash 特化: 数值向量(网格键/体素坐标等无序容器键) */
template<pebble::foundation::arithmetic Ty, usize Dimensions>
struct hash<pebble::foundation::vec<Ty, Dimensions> > {
    usize operator()(const pebble::foundation::vec<Ty, Dimensions> &Value) const noexcept {
        return pebble::foundation::hash::hashVec(Value);
    }
};

/** @brief std::hash 特化: 矩阵 */
template<pebble::foundation::arithmetic Ty, usize Rows, usize Columns>
struct hash<pebble::foundation::matrix<Ty, Rows, Columns> > {
    usize operator()(const pebble::foundation::matrix<Ty, Rows, Columns> &Value) const noexcept {
        return pebble::foundation::hash::hashMatrix(Value);
    }
};
} // namespace std


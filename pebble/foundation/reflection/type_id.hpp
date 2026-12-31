#pragma once
// type_id.hpp — 稳定类型身份(限定名 + 模块 + 哈希 + ABI 指纹)。
//
// 不用 typeid(T).name()(实现定义, 跨编译器不稳), 不用变量地址(跨 DLL
// 边界不一致、重编译即变)。限定名是逻辑唯一键, 哈希只是快速索引;
// AbiTag 混合 size/alignment/特征/编译器标识, 用于拦截"同名字不同类型"
// 的 DLL 混用。

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <foundation/reflection/trait_flags.hpp>
#include <foundation/reflection/type_name.hpp>

namespace foundation{
struct type_id {
    std::string QualifiedName; // 逻辑唯一键 "ns::Vec3"
    std::string Module;        // 注册来源模块(卸载/归属)
    u64         Hash   = 0;    // FNV-1a(QualifiedName), 快速索引(非权威)
    u64         AbiTag = 0;    // size/align/特征/编译器 混合指纹

    auto operator<=>(const type_id&) const = default;
};

namespace reflection{
/**
 * @brief FNV-1a 64(本模块私有实现, 避免依赖 foundation/string 重表)
 * @param Data 字节序列
 * @param ByteCount 字节数
 * @return 64 位哈希
 */
[[nodiscard]] constexpr u64 fnv1aBytes(const u8* Data, usize ByteCount) noexcept {
    u64 Value = 14695981039346656037ULL;
    for (usize Index = 0; Index < ByteCount; ++Index) {
        Value ^= Data[Index];
        Value *= 1099511628211ULL;
    }
    return Value;
}

[[nodiscard]] constexpr u64 fnv1aView(std::string_view View) noexcept {
    // @notice 不逐字符读而直接逐字节: constexpr 下不允许 reinterpret_cast,
    //         char 负值经 unsigned char 化取低 8 位, 与字节语义一致
    u64 Value = 14695981039346656037ULL;
    for (const char C : View) {
        Value ^= static_cast<u64>(static_cast<unsigned char>(C));
        Value *= 1099511628211ULL;
    }
    return Value;
}

// 编译器标识(参与 AbiTag, 与标准库 ABI 共同锁定二进制一致性)
[[nodiscard]] constexpr u32 getCompilerTagOf() noexcept {
#if defined(_MSC_VER)
    return 0u;
#elif defined(__clang__)
    return 2u;
#elif defined(__GNUC__)
    return 1u;
#else
    return 3u;
#endif
}
} // namespace impl

/**
 * @brief 编译期限定名哈希(跨构建稳定的 FNV-1a 常量)
 * @tparam Ty 目标类型
 * @return 64 位哈希
 * @note 优先哈希用户手动声明的限定名(Ty::reflect_qualified), 无声明回退内建提取
 */
template <typename Ty>
[[nodiscard]] constexpr u64 getTypeHashOf() noexcept {
    return reflection::fnv1aView(reflection::getReflectQualifiedNameOf<Ty>());
}

/**
 * @brief 编译期 ABI 指纹: size/alignment/特征/编译器标识 的混合
 * @tparam Ty 目标类型
 * @return 64 位指纹
 */
template <typename Ty>
[[nodiscard]] constexpr u64 getABITagOf() noexcept {
    const ETraitFlag Traits  = computeTraits<Ty>();
    const u8         Bytes[] = {
        // size(小端)
        static_cast<u8>(sizeof(Ty) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 8) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 16) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 24) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 32) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 40) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 48) & 0xFFu),
        static_cast<u8>((sizeof(Ty) >> 56) & 0xFFu),
        // alignment(小端)
        static_cast<u8>(alignof(Ty) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 8) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 16) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 24) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 32) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 40) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 48) & 0xFFu),
        static_cast<u8>((alignof(Ty) >> 56) & 0xFFu),
        // 特征(小端)
        static_cast<u8>(static_cast<u32>(Traits) & 0xFFu),
        static_cast<u8>((static_cast<u32>(Traits) >> 8) & 0xFFu),
        static_cast<u8>((static_cast<u32>(Traits) >> 16) & 0xFFu),
        static_cast<u8>((static_cast<u32>(Traits) >> 24) & 0xFFu),
        // 编译器标识
        static_cast<u8>(reflection::getCompilerTagOf() & 0xFFu),
        static_cast<u8>((reflection::getCompilerTagOf() >> 8) & 0xFFu),
        static_cast<u8>((reflection::getCompilerTagOf() >> 16) & 0xFFu),
        static_cast<u8>((reflection::getCompilerTagOf() >> 24) & 0xFFu),
    };
    return reflection::fnv1aBytes(Bytes, sizeof(Bytes));
}

/**
 * @brief 运行时构造 type_id(内容全部来自编译期常量)
 * @param QualifiedName 限定名
 * @param Module 模块名
 * @param Hash 限定名哈希
 * @param AbiTag ABI 指纹
 * @return type_id 对象
 */
[[nodiscard]] inline type_id makeTypeId(std::string_view QualifiedName,
                                        std::string_view Module,
                                        u64              Hash,
                                        u64              AbiTag) {
    type_id Id;
    Id.QualifiedName = std::string {QualifiedName};
    Id.Module        = std::string {Module};
    Id.Hash          = Hash;
    Id.AbiTag        = AbiTag;
    return Id;
}

/**
 * @brief 按类型推导 type_id
 * @tparam Ty 目标类型
 * @param Module 注册来源模块
 * @return type_id 对象
 */
template <typename Ty>
[[nodiscard]] type_id getTypeIdOf(std::string_view Module) {
    return makeTypeId(reflection::getReflectQualifiedNameOf<Ty>(),
                      Module,
                      getTypeHashOf<Ty>(),
                      getABITagOf<Ty>()
                     );
}
} // namespace foundation

#pragma once
// type_ops.hpp — 类型擦除操作表(生命周期/比较/枚举桥/字符串化)。
//
// 只装"类型自身的事实操作", 不含任何消费者(序列化/脚本绑定)语义;
// 全部函数指针在其定义 TU 内生成, 运行期对 T 的一切内存操作都经由
// 这些指针完成 —— 跨 ABI 安全的根基。能力缺失即 nullptr, 调用期按
// 能力表判定。

#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>

#include <foundation/reflection/trait_flags.hpp>

namespace foundation{
/**
 * @brief 类型擦除操作表(全部可空; 空 = 该能力不存在)
 */
struct type_ops {
    void (*DefaultConstruct)(void*)           = nullptr; // 默认构造(原地)
    void (*CopyConstruct)(void*, const void*) = nullptr; // 拷贝构造(原地)
    void (*MoveConstruct)(void*, void*)       = nullptr; // 移动构造(原地)
    void (*Destroy)(void*)                    = nullptr; // 析构(原地)

    bool (*Equals)(const void*, const void*)  = nullptr; // operator==
    i32 (* Compare)(const void*, const void*) = nullptr; // operator< 三态
    u64 (* Hash)(const void*)                 = nullptr; // std::hash

    i64 (* ToUnderlying)(const void*)  = nullptr; // 枚举 → 底层整型
    bool (*FromUnderlying)(void*, i64) = nullptr; // 底层整型 → 枚举

    void (*ToString)(const void*, std::string&) = nullptr; // 字符串化

    bool IsTriviallyRelocatable = false; // 移动 = memcpy(供 value_box/push 决策)
};

namespace reflection{
template <typename Ty, typename = void>
inline constexpr bool HasDefaultConstructible = false;
template <typename Ty>
inline constexpr bool HasDefaultConstructible<Ty,
                                              std::void_t<decltype(Ty {})>> = true;

template <typename Ty>
void toStringImpl(const void* Mem, std::string& Out) {
    if constexpr (HasMemberToString<Ty>) {
        Out = static_cast<const Ty*>(Mem)->to_string();
    }
    else if constexpr (HasStreamInsert<Ty>) {
        std::ostringstream Stream;
        Stream << *static_cast<const Ty*>(Mem);
        Out = Stream.str();
    }
}
} // namespace impl

/**
 * @brief 编译期生成类型的操作表(能力缺失即 nullptr)
 * @tparam Ty 目标类型
 * @return 操作表
 */
template <typename Ty>
[[nodiscard]] type_ops makeTypeOps() {
    type_ops Ops;
    if constexpr (reflection::HasDefaultConstructible<Ty>) {
        Ops.DefaultConstruct = +[] (void* Mem) {
            std::construct_at(static_cast<Ty*>(Mem));
        };
    }
    if constexpr (std::is_copy_constructible_v<Ty>) {
        Ops.CopyConstruct = +[] (void* Dst, const void* Src) {
            std::construct_at(static_cast<Ty*>(Dst), *static_cast<const Ty*>(Src));
        };
    }
    if constexpr (std::is_move_constructible_v<Ty>) {
        Ops.MoveConstruct = +[] (void* Dst, void* Src) {
            std::construct_at(static_cast<Ty*>(Dst), std::move(*static_cast<Ty*>(Src)));
        };
    }
    if constexpr (!std::is_trivially_destructible_v<Ty>) {
        Ops.Destroy = +[] (void* Mem) {
            std::destroy_at(static_cast<Ty*>(Mem));
        };
    }
    if constexpr (reflection::HasEquals<Ty>) {
        Ops.Equals = +[] (const void* L, const void* R) -> bool {
            return *static_cast<const Ty*>(L) == *static_cast<const Ty*>(R);
        };
    }
    if constexpr (reflection::HasLess<Ty>) {
        Ops.Compare = +[] (const void* L, const void* R) -> i32 {
            const Ty& Left  = *static_cast<const Ty*>(L);
            const Ty& Right = *static_cast<const Ty*>(R);
            if (Left < Right) {
                return -1;
            }
            if (Right < Left) {
                return 1;
            }
            return 0;
        };
    }
    if constexpr (reflection::HasStdHash<Ty>) {
        Ops.Hash = +[] (const void* Mem) -> u64 {
            return static_cast<u64>(std::hash<Ty> {}(*static_cast<const Ty*>(Mem)));
        };
    }
    if constexpr (std::is_enum_v<Ty>) {
        Ops.ToUnderlying = +[] (const void* Mem) -> i64 {
            return static_cast<i64>(*static_cast<const Ty*>(Mem));
        };
        Ops.FromUnderlying = +[] (void* Mem, i64 Value) -> bool {
            *static_cast<Ty*>(Mem) = static_cast<Ty>(Value);
            return true;
        };
    }
    if constexpr (reflection::HasMemberToString<Ty> || reflection::HasStreamInsert<Ty>) {
        Ops.ToString = +[] (const void* Mem, std::string& Out) {
            reflection::toStringImpl<Ty>(Mem, Out);
        };
    }
    Ops.IsTriviallyRelocatable = reflection::IsTriviallyRelocatable<Ty>;
    return Ops;
}
} // namespace foundation

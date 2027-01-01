#pragma once
// ============================================================================
// Flag.hpp — 枚举位集 (pebble::foundation::flag): 全部操作折叠为单条位运算指令
// ============================================================================
// 设计目标: 与手写位运算等价的运行时成本。每个操作都是 O(1) 的单条
// and/or/xor/not; 置位数统计与遍历走硬件指令 popcnt / tzcnt+blsr。
// 函数均为 constexpr/noexcept 的平凡内联, 8 字节以内按值传参走寄存器。
//
// 重载集刻意保持最小: 每个二元运算只有 3 个候选
//   (成员 flag|flag、成员 flag|Enum、自由 Enum|flag),
// 刻意不提供 裸枚举|裸枚举 与 ~裸枚举 的重载 —— 纯枚举组合的返回类型
// 会与其它模块自定义的 enum operator| 产生歧义, 组合应从 flag(枚举) 开始。
// ============================================================================

#include <bit>
#include <cstdint>
#include <type_traits>

#include <foundation/common.hpp>

namespace pebble::foundation{
/**
 * @brief 位集枚举约束: 可作为 flag 底层的枚举类型.
 * @note 底层类型必须为无符号整型且宽度不超过 8 字节, 消除整型提升歧义,
 *       保证 ~/移位等运算被编译器折叠为最干净的单条指令.
 */
template <typename EnumType>
concept enum_flag = std::is_enum_v<EnumType>
                    && std::is_unsigned_v<std::underlying_type_t<EnumType>>
                    && sizeof(std::underlying_type_t<EnumType>) <= 8;

/**
 * @brief 枚举位集的 CRTP 基类: 每个成员都是一条位运算, 无堆分配与临时状态.
 * @tparam EnumType 底层枚举(满足 enum_flag 约束);
 * @tparam Derived  派生类型(CRTP), 使运算符返回具体 flag 类型.
 * @note 内部掩码 Value 为 public: 允许序列化/哈希/后端转换等场景直接与
 *       底层整型互操作(与 std::bitset 公开内部表示的契约一致).
 */
template <enum_flag EnumType, typename Derived>
struct flag_base {
    using underlying_type = std::underlying_type_t<EnumType>;

    underlying_type Value = 0;

    // ---- 构造 ----

    constexpr flag_base() noexcept = default;

    /** @brief 单枚枚举值 -> 位集. */
    constexpr flag_base(EnumType Flag) noexcept
        : Value(static_cast<underlying_type>(Flag)) {
    }

    /** @brief 底层掩码直接构造(序列化/反序列化等裸整型位集场景). */
    explicit constexpr flag_base(underlying_type Mask) noexcept
        : Value(Mask) {
    }

    // ---- 组合(纯函数, 直接构造返回值, 不产生中间对象) ----

    /** @brief 并集. */
    [[nodiscard]] constexpr Derived operator|(flag_base Other) const noexcept {
        return Derived(Value | Other.Value);
    }

    /** @brief 对称差. */
    [[nodiscard]] constexpr Derived operator^(flag_base Other) const noexcept {
        return Derived(Value ^ Other.Value);
    }

    /** @brief 交集. */
    [[nodiscard]] constexpr Derived operator&(flag_base Other) const noexcept {
        return Derived(Value & Other.Value);
    }

    /** @brief 按位取反. */
    [[nodiscard]] constexpr Derived operator~() const noexcept {
        return Derived(static_cast<underlying_type>(~Value));
    }

    // ---- 与裸枚举混用(右侧) ----

    [[nodiscard]] constexpr Derived operator|(EnumType Flag) const noexcept {
        return Derived(Value | static_cast<underlying_type>(Flag));
    }

    [[nodiscard]] constexpr Derived operator^(EnumType Flag) const noexcept {
        return Derived(Value ^ static_cast<underlying_type>(Flag));
    }

    [[nodiscard]] constexpr Derived operator&(EnumType Flag) const noexcept {
        return Derived(Value & static_cast<underlying_type>(Flag));
    }

    // ---- 复合赋值 ----

    constexpr Derived& operator|=(flag_base Other) noexcept {
        Value |= Other.Value;
        return static_cast<Derived &>(*this);
    }

    constexpr Derived& operator^=(flag_base Other) noexcept {
        Value ^= Other.Value;
        return static_cast<Derived &>(*this);
    }

    constexpr Derived& operator&=(flag_base Other) noexcept {
        Value &= Other.Value;
        return static_cast<Derived &>(*this);
    }

    constexpr Derived& operator|=(EnumType Flag) noexcept {
        Value |= static_cast<underlying_type>(Flag);
        return static_cast<Derived &>(*this);
    }

    constexpr Derived& operator^=(EnumType Flag) noexcept {
        Value ^= static_cast<underlying_type>(Flag);
        return static_cast<Derived &>(*this);
    }

    constexpr Derived& operator&=(EnumType Flag) noexcept {
        Value &= static_cast<underlying_type>(Flag);
        return static_cast<Derived &>(*this);
    }

    // ---- 比较 ----

    [[nodiscard]] constexpr bool operator==(flag_base Other) const noexcept {
        return Value == Other.Value;
    }

    [[nodiscard]] constexpr bool operator!=(flag_base Other) const noexcept {
        return Value != Other.Value;
    }

    [[nodiscard]] constexpr bool operator==(EnumType Flag) const noexcept {
        return Value == static_cast<underlying_type>(Flag);
    }

    [[nodiscard]] constexpr bool operator!=(EnumType Flag) const noexcept {
        return Value != static_cast<underlying_type>(Flag);
    }

    // ---- 查询 ----

    /** @brief 非空判定(等价于 any()), 仅用于布尔上下文. */
    constexpr explicit operator bool() const noexcept {
        return Value != 0;
    }

    /**
     * @brief 是否含掩码中的任意一位(any 语义).
     * @param Mask 待查询掩码(可为组合值);
     * @return 与 Mask 存在公共置位时为 true.
     */
    [[nodiscard]] constexpr bool hasAny(EnumType Mask) const noexcept {
        return (Value & static_cast<underlying_type>(Mask)) != 0;
    }

    /**
     * @brief 是否包含掩码的全部位(all 语义).
     * @param Mask 待查询掩码(可为组合值);
     * @return 全部置位均存在时为 true; Mask 为 0 时恒为 true.
     */
    [[nodiscard]] constexpr bool hasAll(EnumType Mask) const noexcept {
        return (Value & static_cast<underlying_type>(Mask)) == static_cast<underlying_type>(Mask);
    }

    /**
     * @brief 置位数统计.
     * @return 置位数量, 范围 [0, 位宽]; 编译为 popcnt/cnt 硬件指令, O(1).
     */
    [[nodiscard]] constexpr u32 count() const noexcept {
        return static_cast<u32>(std::popcount(Value));
    }

    /** @brief 是否存在任意置位. */
    [[nodiscard]] constexpr bool any() const noexcept {
        return Value != 0;
    }

    /** @brief 是否无任何置位. */
    [[nodiscard]] constexpr bool none() const noexcept {
        return Value == 0;
    }

    /**
     * @brief 按位权从低到高遍历每个置位, 逐个回调对应枚举值.
     * @tparam Callback 回调类型(签名: void(EnumType));
     * @param Visitor 回调; 每次携带一个单位置位的枚举值.
     * @note 用 countr_zero(tzcnt/ctz) 定位 + 清最低置位(blsr)推进, 迭代次数
     *       等于置位数而非位宽; 回调不得抛出异常(整体 noexcept).
     */
    template <typename Callback>
    constexpr void forEachSet(Callback&& Visitor) const noexcept {
        underlying_type Remaining = Value;
        while (Remaining != 0) {
            u32 const BitIndex = static_cast<u32>(std::countr_zero(Remaining));
            Visitor(static_cast<EnumType>(underlying_type {1} << BitIndex));
            Remaining = static_cast<underlying_type>(Remaining & (Remaining - 1));
        }
    }

    // ---- 修改 ----

    /** @brief 置位. */
    constexpr void set(EnumType Mask) noexcept {
        Value |= static_cast<underlying_type>(Mask);
    }

    /** @brief 清位. */
    constexpr void clear(EnumType Mask) noexcept {
        Value &= static_cast<underlying_type>(~static_cast<underlying_type>(Mask));
    }

    /**
     * @brief 按条件置位/清位(折叠为掩码运算, 无分支).
     * @param Mask 目标掩码;
     * @param On   true 置位, false 清位.
     */
    constexpr void set(EnumType Mask, bool On) noexcept {
        On ? set(Mask) : clear(Mask);
    }
};

/**
 * @brief 枚举位集(默认 flag 容器).
 * @tparam EnumType 底层枚举(满足 enum_flag 约束).
 * @note 需要为特定枚举挂载额外接口时, 直接继承
 *       flag_base<EnumType, 自定义派生类型> 即可.
 */
template <enum_flag EnumType>
struct flag : public flag_base<EnumType, flag<EnumType>> {
    using base_type = flag_base<EnumType, flag<EnumType>>;
    using base_type::base_type;
};

// ---------------------------------------------------------------------------
// 裸枚举与 flag 混用(左操作数为裸枚举): 直接操作底层掩码,
// 不经临时 flag 构造; ADL 经右侧 flag 参数可见.
// ---------------------------------------------------------------------------

/** @brief 枚举 | flag. */
template <enum_flag EnumType>
[[nodiscard]] constexpr flag<EnumType> operator|(EnumType Left, flag<EnumType> Right) noexcept {
    using underlying_type = std::underlying_type_t<EnumType>;
    return flag<EnumType>(static_cast<underlying_type>(Left) | Right.Value);
}

/** @brief 枚举 ^ flag. */
template <enum_flag EnumType>
[[nodiscard]] constexpr flag<EnumType> operator^(EnumType Left, flag<EnumType> Right) noexcept {
    using underlying_type = std::underlying_type_t<EnumType>;
    return flag<EnumType>(static_cast<underlying_type>(Left) ^ Right.Value);
}

/** @brief 枚举 & flag. */
template <enum_flag EnumType>
[[nodiscard]] constexpr flag<EnumType> operator&(EnumType Left, flag<EnumType> Right) noexcept {
    using underlying_type = std::underlying_type_t<EnumType>;
    return flag<EnumType>(static_cast<underlying_type>(Left) & Right.Value);
}
} // namespace pebble::foundation

//
// Created by Lzorn on 2026/12/29.
//

#ifndef PEBBLE_HASH_TABLE_COMMON_HPP
#define PEBBLE_HASH_TABLE_COMMON_HPP

#include <foundation/utilities/ctrl_byte_group.hpp>
#include <foundation/math/common.hpp>
#include <foundation/math/hash.hpp>
#include <foundation/common.hpp>

namespace pebble::foundation::impl {

using mask_type = ctrl_byte_group::mask_type;

// 控制字节组大小（16 槽）。
constexpr usize GroupSize = ctrl_byte_group::GroupSize;

// --------------------------------------------------------------------------
// 哈希终结器：扩散熵，使弱哈希（恒等、步进等）在 2 的幂桶数下仍能良好分布。
// 算法本体统一位于 foundation/math/Hash.hpp（hash::mixHash → splitmix64 / fmix32）。
// --------------------------------------------------------------------------
constexpr inline usize mixHash(usize X) noexcept {
    return hash::mixHash(X);
}

// 取（混合后）哈希的高 7 位：0..127，永不为 0xFF 空标记。
constexpr std::uint8_t getFingerprintOf(usize HashValue) noexcept {
    return static_cast<std::uint8_t>(HashValue >> (sizeof(usize) * 8 - 7));
}

// 16 槽组内位于 `From` 及其之后的控制字节槽位掩码。
constexpr mask_type getTailMask(usize From) noexcept {
    return static_cast<mask_type>(~((mask_type{1} << From) - 1));
}

// 2 的幂向上取整（下限 16，上限为最高位）。
constexpr inline usize roundupPowerOfTwo(usize Value) noexcept {
    if (Value <= 16) {
        return 16;
    }
    const usize Top = usize{1} << (std::numeric_limits<usize>::digits - 1);
    if (Value > Top) {
        return Top;
    }
    usize P = 16;
    while (P < Value) {
        P <<= 1;
    }
    return P;
}

// 槽位下标 -> 控制字节组下标 / 组内偏移。
constexpr usize getGroupIndexOf(usize SlotIndex) noexcept {
    return SlotIndex / GroupSize;
}

constexpr usize getSlotInGroup(usize SlotIndex) noexcept {
    return SlotIndex % GroupSize;
}

}

#endif //PEBBLE_SANDBOX_HASH_TABLE_COMMON_HPP

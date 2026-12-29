//
// Created by Lzorn on 2026/12/29.
//

#ifndef PEBBLE_SANDBOX_CTRL_BYTE_GROUP_HPP
#define PEBBLE_SANDBOX_CTRL_BYTE_GROUP_HPP

#include <foundation/common.hpp>

namespace pebble::foundation {
class ctrl_byte_group {
public:
    static constexpr usize GroupSize = 16;
    static constexpr u8 EmptyByte = 0xFF;
    using mask_type = u16;

    ctrl_byte_group() noexcept { std::memset(Bytes, EmptyByte, GroupSize); }

    [[nodiscard]] mask_type matchFingerprint(std::uint8_t Fingerprint) const noexcept {
#if HAS_SSE2
        const __m128i Vec    = _mm_load_si128(reinterpret_cast<const __m128i*>(Bytes));
        const __m128i Target = _mm_set1_epi8(static_cast<char>(Fingerprint));
        return static_cast<mask_type>(_mm_movemask_epi8(_mm_cmpeq_epi8(Vec, Target)));
#elif HAS_NEON
        const uint8x16_t Vec    = vld1q_u8(Bytes);
        const uint8x16_t Target = vdupq_n_u8(Fingerprint);
        const uint8x16_t Eq     = vceqq_u8(Vec, Target);
        // NEON 没有直接 move mask，用标量提取
        mask_type Mask = 0;
        alignas(16) u8 Tmp[16];
        vst1q_u8(Tmp, Eq);
        for (usize I = 0; I < 16; ++I) {
            Mask |= (Tmp[I] ? (1u << I) : 0u);
        }
        return Mask;
#else
        mask_type Mask = 0;
        for (usize I = 0; I < GroupSize; ++I) {
            if (Bytes[I] == Fingerprint) {
                Mask |= (mask_type{1} << I);
            }
        }
        return Mask;
#endif
    }

    [[nodiscard]] mask_type matchEmpty() const noexcept { return matchFingerprint(EmptyByte); }

    void set(usize Index, u8 Value) noexcept { Bytes[Index] = Value; }
    [[nodiscard]] u8 get(usize Index) const noexcept { return Bytes[Index]; }

private:
    alignas(16) u8 Bytes[GroupSize];
};
}
#endif //PEBBLE_SANDBOX_CTRL_BYTE_GROUP_HPP

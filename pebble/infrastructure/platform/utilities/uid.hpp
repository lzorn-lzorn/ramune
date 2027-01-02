#pragma once

#include <cstdint>
#include <atomic>
#include <random>
#include <span>
#include <string_view>
#include <string>

#include <foundation/common.hpp>

namespace pebble::infra{
inline std::atomic<uint64_t> GNextHandleId = { 0 };

// 布局: A/B/C/D 四个 uint32, 与 Windows GUID 的 Data1 / Data2 / Data3 / Data4 一一对应.
struct uid
{
    u32 A{0};
    u32 B{0};
    u32 C{0};
    u32 D{0};

    constexpr uid() noexcept = default;
    constexpr uid(u32 InA, u32 InB, u32 InC, u32 InD) noexcept
        : A(InA), B(InB), C(InC), D(InD) {}

    static u8 const* asBytes(const uid& Id) noexcept {
        return reinterpret_cast<u8 const*>(&Id);
    }

    static u8 * asBytes(uid& Id) noexcept {
        return reinterpret_cast<u8*>(&Id);
    }

    static uid makeGUIdWithoutBackend();

    // 平台底层最后手段(仅 os 后端回退调用): 本地随机数直接生成.
    // 上层一律经 platform::os::self().makeUId() 创建, 不要直接调用.
    static uid makeRandomUid() noexcept;

    // 非全零即为有效.
    [[nodiscard]] constexpr bool isValid() const noexcept { return (A | B | C | D) != 0; }
    void invalidate() noexcept { A = B = C = D = 0; }

    // 转为 "XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX"(可选大括号).
    [[nodiscard]] std::string toString(bool WithBraces = false) const;

    // 从字符串解析(容忍可选大括号与连字符); 失败返回 false 且不改动 OutGuid.
    static bool parse(std::string_view Text, uid& OutGuid);

    [[nodiscard]] constexpr bool operator==(const uid& Other) const noexcept
    {
        return A == Other.A && B == Other.B && C == Other.C && D == Other.D;
    }
    [[nodiscard]] constexpr bool operator!=(const uid& Other) const noexcept { return !(*this == Other); }

    // 字典序比较, 供有序容器使用.
    [[nodiscard]] constexpr bool operator<(const uid& Other) const noexcept
    {
        if (A != Other.A) return A < Other.A;
        if (B != Other.B) return B < Other.B;
        if (C != Other.C) return C < Other.C;
        return D < Other.D;
    }

    [[nodiscard]] constexpr u32 operator[](usize Index) const noexcept
    {
        switch (Index)
        {
        case 0: return A;
        case 1: return B;
        case 2: return C;
        default: return D;
        }
    }
    [[nodiscard]] u32& operator[](usize Index) noexcept
    {
        switch (Index)
        {
        case 0: return A;
        case 1: return B;
        case 2: return C;
        default: return D;
        }
    }

    // 哈希: 与 UE GetTypeHash(FGuid) 一致, 四个分量的异或.
    [[nodiscard]] constexpr u32 getHash() const noexcept { return A ^ B ^ C ^ D; }
};

} // namespace infra

namespace std{
template <>
struct hash<pebble::infra::uid>
{
    usize operator()(const pebble::infra::uid& Id) const noexcept
    {
        return static_cast<usize>(Id.getHash());
    }
};
}


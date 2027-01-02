
#include <string_view>
#include <optional>
#include <string>

#include <infrastructure/platform/os.hpp>
#include <infrastructure/platform/utilities/uid.hpp>
#include <foundation/common.hpp>

namespace{
i32 asHexValue(char C) noexcept {
    if (C >= '0' && C <= '9') {
        return C - '0';
    }
    if (C >= 'a' && C <= 'f') {
        return C - 'a' + 10;
    }
    if (C >= 'A' && C <= 'F') {
        return C - 'A' + 10;
    }
    return -1;
}

std::optional<u32> isParsedHex(std::string_view Text) noexcept {
    u32 Value = 0;
    for (char const C : Text) {
        Value <<= 4;
        if (C >= '0' && C <= '9') {
            Value |= static_cast<u32>(C - '0');
        } else if (C >= 'a' && C <= 'f') {
            Value |= static_cast<u32>(C - 'a' + 10);
        } else if (C >= 'A' && C <= 'F') {
            Value |= static_cast<u32>(C - 'A' + 10);
        } else {
            return std::nullopt;
        }
    }
    return Value;
}

}

namespace pebble::infra{

uid uid::makeGUIdWithoutBackend() {
    // 统一经平台底层单例创建(原生 GUID 能力, 失败时内部回退);
    // 上层不再直接生成, 保证生成路径可被平台层统一管控.
    return platform::os::self().makeUId();
}

uid uid::makeRandomUid() noexcept {
    uid Ret {};

    static thread_local std::mt19937_64 Rng { std::random_device{}() };
    u64 const High = Rng();
    u64 const Low = Rng();

    u8* Bytes = asBytes(Ret);

    std::memcpy(Bytes, &High, sizeof(High));
    std::memcpy(Bytes + sizeof(High), &Low, sizeof(Low));

    return Ret;
}

std::string uid::toString(bool WithBraces) const {
    // 8-4-4-4-12 布局: A(8) - B低16(4) - C低16(4) - D高16(4) - D低16(8, 前补零).
    // 尾部后 8 位十六进制即 Data4[4..7], 本类型未存储, 恒输出 0000 占位.
    char Buffer[40];   // 36 字符 + 2 大括号 + '\0' = 39
    if (WithBraces) {
        std::snprintf(Buffer, sizeof(Buffer), "{%08X-%04X-%04X-%04X-%08X}",
                      A, B & 0xFFFFu, C & 0xFFFFu, D >> 16, D & 0xFFFFu);
    } else {
        std::snprintf(Buffer, sizeof(Buffer), "%08X-%04X-%04X-%04X-%08X",
                      A, B & 0xFFFFu, C & 0xFFFFu, D >> 16, D & 0xFFFFu);
    }
    return std::string(Buffer);
}


bool uid::parse(std::string_view Text, uid &OutGuid) {
    // 可选大括号: 必须成对出现, 单边出现视为非法.
    std::string_view Body = Text;
    if (!Body.empty() && Body.front() == '{') {
        if (Body.size() < 2 || Body.back() != '}') {
            return false;
        }
        Body.remove_prefix(1);
        Body.remove_suffix(1);
    } else if (!Body.empty() && Body.back() == '}') {
        return false;
    }

    // 允许三种形态:
    //   * 32 字符带连字符(toString 输出: 8-4-4-4-8, 连字符位于 8/13/18/23);
    //   * 36 字符带连字符(外部完整 GUID: 8-4-4-4-12, 尾部 4 位十六进制仅校验
    //     不存储, 对应 Data4[4..7]);
    //   * 32 字符无连字符(紧凑 8-8-8-8 形态).
    // 其余长度/布局直接拒绝。
    bool Canonical = false;
    if (Body.size() == 32 || Body.size() == 36) {
        Canonical = Body[8] == '-' && Body[13] == '-' && Body[18] == '-' && Body[23] == '-';
        if (!Canonical && Body.size() != 32) {
            return false;   // 36 字符必须带标准连字符布局
        }
    } else {
        return false;
    }

    uid Parsed;
    if (Canonical) {
        // 公共段: A[0,8) B[9,13) C[14,18) T0[19,23); 末段 8 字符 [24,32)
        // 为 toString 布局(高 4 位 hex 恒 0, 低 4 位 = D 低 16 位);
        // 36 字符形态额外带 T2[32,36)(Data4[4..7], 仅校验不存储).
        const auto PA = isParsedHex(Body.substr(0, 8));
        const auto PB = isParsedHex(Body.substr(9, 4));
        const auto PC = isParsedHex(Body.substr(14, 4));
        const auto T0 = isParsedHex(Body.substr(19, 4));
        const auto T1 = isParsedHex(Body.substr(24, 8));
        if (!PA || !PB || !PC || !T0 || !T1) {
            return false;
        }
        if (Body.size() == 36) {
            const auto T2 = isParsedHex(Body.substr(32, 4));
            if (!T2) {
                return false;
            }
        }
        Parsed.A = *PA;
        Parsed.B = *PB;
        Parsed.C = *PC;
        Parsed.D = (*T0 << 16) | (*T1 & 0xFFFFu);
    } else {
        // 紧凑形态: A[0,8) B[8,12) C[12,16) D[16,24); [24,32) 必须为合法十六进制
        // (与 toString 的 8-4-4-4-12 布局不同, 兼容外部 8-8-8-8 文本).
        const auto PA = isParsedHex(Body.substr(0, 8));
        const auto PB = isParsedHex(Body.substr(8, 8));
        const auto PC = isParsedHex(Body.substr(16, 8));
        const auto PD = isParsedHex(Body.substr(24, 8));
        if (!PA || !PB || !PC || !PD) {
            return false;
        }
        Parsed.A = *PA;
        Parsed.B = *PB;
        Parsed.C = *PC;
        Parsed.D = *PD;
    }

    OutGuid = Parsed;   // 仅在整体成功时写入, 失败路径保持 OutGuid 不变
    return true;
}

}

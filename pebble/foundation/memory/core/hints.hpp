//
// hints.hpp — 分配提示与查询结构
//
// alloc_hints 是"路由与监控的分组依据", 只影响性能与可观测性, 不影响正确性:
//   * Lifetime —— 帧分配器路由、GC 代际、监控分组;
//   * Tag      —— 资源域/调用者分组(进监控注册表);
//   * Frame    —— 当前帧号(帧分配器/监控打标);
//   * CallSite —— 调用者地址哈希, 监控开启时由门面自动捕获。
//

#pragma once

#include <foundation/type.hpp>

namespace pebble::foundation::memory {

enum class ELifetime : u8 {
    Default    = 0,  // 默认生命周期
    Transient  = 1,  // 帧内临时(可路由到帧分配器)
    Persistent = 2,  // 长期存活
    GcManaged  = 3,  // GC 托管对象(带 gc_header)
};

enum class EAllocFlag : u32 {
    ZeroMem = 1u << 0,  // 分配后清零(命名避开 Windows ZeroMemory 宏)
};

struct alloc_hints {
    u32       Frame{};
    u32       Tag{};
    u32       Flags{};
    u32       CallSite{};                       // 调用者地址哈希(监控开启时有效)
    ELifetime Lifetime{ELifetime::Default};
};

/**
 * @brief 指针反查结果(中央池 probeBlock): 释放路径"不信任调用方尺寸"的依据。
 */
struct block_info {
    bool       Valid{};
    u16        ClassIndex = 0xFFFF;
    u32        BlockSize{};
    std::byte* Raw{};
};

} // namespace pebble::foundation::memory

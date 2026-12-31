//
// build.hpp — 编译开关导入层
//
// 所有可选能力(监控 / 保护 / 空闲链混淆 / UAF 隔离)都由 CMake 以 PUBLIC
// 定义下发; 头内提供默认值(全关)以便脱离 CMake 独立编译时行为一致。
// 本模块不依赖任何引擎组件, 只使用 C++ 标准库。
//

#pragma once

#include <foundation/type.hpp>

#ifndef NEWMEM_ENABLE_MONITORING
#   define NEWMEM_ENABLE_MONITORING 0
#endif

#ifndef NEWMEM_ENABLE_GUARDS
#   define NEWMEM_ENABLE_GUARDS 0
#endif

#ifndef NEWMEM_ENABLE_FREELIST_PROTECTION
#   define NEWMEM_ENABLE_FREELIST_PROTECTION 0
#endif

#ifndef NEWMEM_ENABLE_UAF_QUARANTINE
#   define NEWMEM_ENABLE_UAF_QUARANTINE 0
#endif

#ifndef NEWMEM_ENABLE_GLOBAL_NEW
#   define NEWMEM_ENABLE_GLOBAL_NEW 0
#endif

namespace pebble::foundation::memory {

// 监控(计数器 + 事件环 + 实时区间注册表): 开启后分配/释放热路径多一次哈希与
// 原子计数, 关闭时零开销。
inline constexpr bool MonitoringEnabled          = NEWMEM_ENABLE_MONITORING != 0;

// 内存保护(守卫头 + canary + 前后守卫 + 释放投毒): 关闭时布局零开销。
inline constexpr bool GuardsEnabled              = NEWMEM_ENABLE_GUARDS != 0;

// 空闲链指针混淆: 空闲块内嵌 next 指针按(盐 ^ 块地址)编码, 写坏即非法地址。
inline constexpr bool FreelistProtectionEnabled  = NEWMEM_ENABLE_FREELIST_PROTECTION != 0;

// UAF 隔离队列: 释放先入无锁环延迟复用, 超过预算才真正归还。
inline constexpr bool UafQuarantineEnabled       = NEWMEM_ENABLE_UAF_QUARANTINE != 0;

// 全局 operator new/delete 覆盖(new_delete.cpp, 需显式链接)。
inline constexpr bool GlobalNewEnabled           = NEWMEM_ENABLE_GLOBAL_NEW != 0;

} // namespace pebble::foundation::memory

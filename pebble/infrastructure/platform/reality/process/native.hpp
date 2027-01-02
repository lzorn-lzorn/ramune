// native.hpp —— 平台桥(内部头文件, 不对外).
//
// 定位: reality/process 平台无关层与 reality/os/<平台> 后端的桥接点.
//   * 元信息原生查询: 仅在树外进程与"出生快照定格"(库启动/创建时一次)
//     时使用 —— 常规元数据查询走进程树, 不经过这里;
//   * 采样计数器: sampling.cpp(平台无关)负责把两次计数器的增量换算成
//     百分比/速率, 各平台目录下的 sampling.cpp 只负责读取原生计数器.
// 仅被 reality/process 模块内部包含.

#pragma once

#include <expected>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/common.hpp>
#include <infrastructure/platform/reality/process/process_info.hpp>

namespace pebble::infra::platform::impl {

/**
 * @brief 原生查询任意进程元信息(树外进程与出生快照定格用).
 * @return 进程信息; 进程不存在时 Windows 返回 IsRunning=false 的快照,
 *         POSIX 返回 Code=ESRCH 的 platform_error
 */
std::expected<process_info, platform_error> queryNativeProcessInfo(process_id Pid);

/**
 * @brief 原生枚举系统全部进程.
 */
std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateNativeProcesses();

/**
 * @brief 原生探测任意进程是否存在(非阻塞).
 */
bool isNativeProcessRunning(process_id Pid) noexcept;

/**
 * @brief 单进程原生计数器(一次性读取, 不缓存状态).
 */
struct process_counters {
    u64 CpuTimeNs{0};            ///< 用户态+内核态累计 CPU 时间
    usize ResidentBytes{0};      ///< 物理内存占用
    usize VirtualBytes{0};       ///< 虚拟地址空间
    u32 SocketCount{0};          ///< 网络套接字数(尽力而为; 读不到为 0)
    i64 NetBytesSent{-1};        ///< 累计发送字节; -1 = 平台不支持/不可读
    i64 NetBytesReceived{-1};    ///< 累计接收字节; -1 = 平台不支持/不可读
};

/**
 * @brief 整机原生计数器(一次性读取, 不缓存状态).
 * @note CpuBusyTicks/CpuTotalTicks 为平台原生刻度, 只用于两次采样间的
 *       比值, 单位在相除时抵消.
 */
struct system_counters {
    u64 CpuBusyTicks{0};
    u64 CpuTotalTicks{0};
    usize TotalMemoryBytes{0};
    usize AvailableMemoryBytes{0};
    u64 NetBytesSent{0};         ///< 开机以来累计发送字节
    u64 NetBytesReceived{0};     ///< 开机以来累计接收字节
};

/**
 * @brief 读取单进程原生计数器(进程不存在返回 Code=ESRCH).
 */
std::expected<process_counters, platform_error> readProcessCounters(process_id Pid);

/**
 * @brief 读取整机原生计数器.
 */
std::expected<system_counters, platform_error> readSystemCounters();

} // namespace pebble::infra::platform::impl

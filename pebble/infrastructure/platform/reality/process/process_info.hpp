// process_info.hpp —— 进程元信息查询.
//
// 定位: 只读查询任意进程的"元信息" —— 进程是什么(名字/路径/命令行)、
// 与谁相关(父进程/子进程/线程)、处于什么状态(存活/僵尸/优先级).
// 消耗性指标(CPU/内存/网络占用)不在此处, 见同目录 sampling.hpp 的利用率
// 采样.
//
// 查询路径: 树内进程(库启动的 self 与 spawn 创建的子进程)的元数据保存
// 在 process 对象自身并经进程树维护, 查询零系统调用; 树外进程退化到
// 原生查询(见 native.hpp 的 queryNativeProcessInfo). 树内进程的
// ThreadCount/Priority 等动态字段为"出生快照"定格值(创建时一次系统
// 查询), 实时口径请使用 sampling 接口.
//
// 所有可能失败的 API 返回 std::expected<..., platform_error>, 绝不抛异常.

#pragma once

#include <expected>
#include <string>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/common.hpp>

namespace pebble::infra::platform {

using process_id = u64;

/// 无效进程号(默认构造的 process 对象/未查到进程时的哨兵).
inline constexpr process_id InvalidProcessId = 0;

/**
 * @brief 进程元信息快照(描述性信息, 不含利用率).
 * @note StartTime 为平台时钟刻度(Windows: 100ns 自 1601; Linux: 时钟
 *       tick; macOS: Unix 秒), 仅用于同平台下校验进程身份, 不可跨平台比较.
 * @note Priority 语义近似 nice 值: Linux/macOS 为 nice(-20..19, 越小越
 *       优先); Windows 为映射后的基础优先级(4..24, 越大越优先, 方向与
 *       POSIX 相反), 仅用于同平台展示/比较.
 */
struct process_info {
    process_id Pid{InvalidProcessId};
    process_id ParentPid{InvalidProcessId};
    u64 ChildCount{0};          ///< 直接子进程数(树内进程为结构维护值)
    u32 ThreadCount{0};         ///< 线程数(树内进程为出生快照定格值)
    i32 Priority{0};            ///< 调度优先级(nice 语义, 平台差异见类注)
    bool IsRunning{false};      ///< 树内进程为生命周期维护的缓存状态
    bool IsZombie{false};       ///< 已退出未回收(仅 POSIX 会上报)
    u64 StartTime{0};           ///< 平台刻度启动时间
    std::string Name;           ///< 可执行文件名
    std::string ImagePath;      ///< 完整路径
    std::string CommandLine;    ///< 完整命令行(平台不支持或权限不足时为空)
};

/**
 * @brief 查询任意进程元信息.
 * @param Pid 进程号
 * @return 进程信息; 进程不存在时 Windows 返回 IsRunning=false 的快照,
 *         POSIX 返回 Code=ESRCH 的 platform_error
 */
std::expected<process_info, platform_error> queryProcessInfo(process_id Pid);

/**
 * @brief 枚举系统全部进程.
 * @return 元信息列表(不含路径与命令行等昂贵字段, 按需再 queryProcessInfo)
 */
std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateProcesses();

/**
 * @brief 任意进程是否存在(非阻塞).
 * @return true 表示进程存在(含 POSIX 僵尸); false 表示不存在或查询失败
 */
bool isProcessRunning(process_id Pid) noexcept;

} // namespace pebble::infra::platform

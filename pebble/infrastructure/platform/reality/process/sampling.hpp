// sampling.hpp —— 利用率采样: CPU / 内存 / 网络.
//
// 定位: 与 process_info.hpp 的"元信息"(描述性)互补, 这里提供"消耗性"
// 指标的双采样查询. CPU 占用率不是单次查询可得的绝对量, 必须基于两次
// 采样之间的增量计算 —— 本模块提供两种形态:
//   * 无状态自由函数 queryProcessUtilization / querySystemUtilization:
//     调用方自持上次快照并经 Prev 传入(模块本身无隐藏状态);
//   * 有状态 sampler 类: 内部缓存上次采样, 适合固定周期轮询.
// 首次采样 CpuPercent/网络速率均为 0(尚无增量).
//
// 平台支持矩阵(不支持时字段为 0 或 -1):
//   * 每进程网络字节数: Linux 读 /proc/<pid>/net/dev(需 root, 常不可用);
//     Windows/macOS 无公开的每进程流量接口 → NetBytesSent/Received = -1;
//   * SocketCount 三平台均尽力而为(打开的网络套接字数, 无权限时为 0);
//   * GpuPercent 恒为 -1(不支持的哨兵, 预留扩展).
//
// 所有可能失败的 API 返回 std::expected<..., platform_error>, 绝不抛异常.

#pragma once

#include <chrono>
#include <expected>
#include <memory>

#include <foundation/type.hpp>
#include <infrastructure/platform/common.hpp>
#include <infrastructure/platform/reality/process/process_info.hpp>

namespace pebble::infra::platform {

using clock_type = std::chrono::steady_clock;

/**
 * @brief 单进程利用率快照(双采样: 首次 CpuPercent 为 0).
 * @note CpuPercent 为"占用核数百分比": 多线程满载可超过 100(例如 4 核上
 *       单进程满载 ≈ 400); 需要整机口径时除以核心数.
 * @note CpuTimeNs 为累计 CPU 时间, 既作双采样基数, 也可直接读作"该进程
 *       已消耗多少 CPU".
 * @note NetBytesSent/Received = -1 表示平台不支持每进程流量统计.
 */
struct process_utilization {
    process_id Pid{InvalidProcessId};
    f64 CpuPercent{0.0};
    u64 CpuTimeNs{0};            ///< 用户态+内核态累计 CPU 时间
    usize ResidentBytes{0};      ///< 物理内存占用
    usize VirtualBytes{0};       ///< 虚拟地址空间
    f64 MemoryPercent{0.0};      ///< 相对整机物理内存; 整机总量未知时为 0
    u32 SocketCount{0};          ///< 打开的网络套接字数(尽力而为)
    i64 NetBytesSent{-1};        ///< 累计发送字节; -1 = 平台不支持
    i64 NetBytesReceived{-1};    ///< 累计接收字节; -1 = 平台不支持
    clock_type::time_point SampleTime{};
};

/**
 * @brief 整机利用率快照(双采样: 首次 CpuPercent/速率为 0).
 * @note CpuPercent 为 0..100 的整机口径(全部核心合计为 100).
 * @note CpuBusyTicks/CpuTotalTicks 为平台原生刻度, 仅作下次采样的比值
 *       基数, 不可跨平台比较.
 * @note NetBytesReceived/Sent 为开机以来累计字节; 速率字段为其双采样导数.
 * @note GpuPercent 恒为 -1(不支持的哨兵).
 */
struct system_utilization {
    f64 CpuPercent{0.0};
    u64 CpuBusyTicks{0};         ///< 平台原生刻度(内部基数)
    u64 CpuTotalTicks{0};        ///< 平台原生刻度(内部基数)
    usize TotalMemoryBytes{0};
    usize AvailableMemoryBytes{0};
    f64 MemoryPercent{0.0};
    u64 NetBytesReceived{0};     ///< 开机以来累计接收字节
    u64 NetBytesSent{0};         ///< 开机以来累计发送字节
    f64 NetReceiveRateBps{0.0};  ///< 双采样接收速率(字节/秒)
    f64 NetSendRateBps{0.0};     ///< 双采样发送速率(字节/秒)
    f64 GpuPercent{-1.0};
    clock_type::time_point SampleTime{};
};

/**
 * @brief 查询单进程利用率.
 * @param Pid 进程号
 * @param Prev 上次快照(计算 CpuPercent 用; 首次传 nullptr)
 */
std::expected<process_utilization, platform_error>
queryProcessUtilization(process_id Pid, process_utilization const* Prev = nullptr);

/**
 * @brief 查询整机利用率.
 * @param Prev 上次快照(计算 CpuPercent 与网络速率用; 首次传 nullptr)
 */
std::expected<system_utilization, platform_error>
querySystemUtilization(system_utilization const* Prev = nullptr);

/**
 * @brief 单进程利用率采样器(可移动不可复制): 内部缓存上次采样.
 * @note 进程重启后计数器会回落, 采样器自动识别并重新计零.
 */
class process_sampler {
public:
    process_sampler() noexcept;
    ~process_sampler();
    process_sampler(process_sampler&& Other) noexcept;
    process_sampler& operator=(process_sampler&& Other) noexcept;
    process_sampler(process_sampler const&) = delete;
    process_sampler& operator=(process_sampler const&) = delete;

    /**
     * @brief 采样一次; 与上次采样的增量计算 CpuPercent(首次为 0).
     */
    std::expected<process_utilization, platform_error> sample(process_id Pid);

    /// 丢弃缓存的上次采样(下次 sample 视为首次).
    void reset() noexcept;

private:
    struct sampler_state;
    std::unique_ptr<sampler_state> State;
};

/**
 * @brief 整机利用率采样器(可移动不可复制): 内部缓存上次采样.
 */
class system_sampler {
public:
    system_sampler() noexcept;
    ~system_sampler();
    system_sampler(system_sampler&& Other) noexcept;
    system_sampler& operator=(system_sampler&& Other) noexcept;
    system_sampler(system_sampler const&) = delete;
    system_sampler& operator=(system_sampler const&) = delete;

    /**
     * @brief 采样一次; 与上次采样的增量计算 CpuPercent 与网络速率(首次为 0).
     */
    std::expected<system_utilization, platform_error> sample();

    /// 丢弃缓存的上次采样(下次 sample 视为首次).
    void reset() noexcept;

private:
    struct sampler_state;
    std::unique_ptr<sampler_state> State;
};

} // namespace pebble::infra::platform

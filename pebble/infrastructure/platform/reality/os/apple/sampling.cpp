// apple/sampling.cpp —— macOS 利用率计数器后端.
//
// 实现要点:
//   * 进程: proc_pidinfo(PROC_PIDTASKINFO) 一次性给出累计 CPU 时间(纳秒,
//     无需换算)、常驻/虚拟内存; 套接字数经 PROC_PIDLISTFDS +
//     proc_pidfdinfo(PROC_PIDFDSOCKETINFO) 逐 fd 判定网络域; 每进程网络
//     字节无公开接口 → 置 -1;
//   * 整机: host_statistics64(HOST_CPU_LOAD_INFO) 的 tick 计数做双采样
//     比值; 内存 = sysctl hw.memsize(总量) + HOST_VM_INFO(可用 ≈
//     free + inactive + speculative); 网络 = sysctl NET_RT_IFLIST2 累加
//     非回环接口 ifi_ibytes/ifi_obytes.

#include <infrastructure/platform/reality/process/native.hpp>

#include <cerrno>

#include <libproc.h>
#include <mach/mach.h>
#include <net/if.h>
#include <net/if_var.h>
#include <net/route.h>
#include <sys/socketvar.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief 打开的网络套接字数: PROC_PIDLISTFDS + PROC_PIDFDSOCKETINFO,
 *        只计网络域(IN/TCP), 失败为 0(尽力而为).
 */
u32 countOpenSockets(process_id Pid) {
    i32 const ListSize = ::proc_pidinfo(
        static_cast<i32>(Pid), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (ListSize <= 0) {
        return 0;
    }
    foundation::dynamic_array<u8> Buffer(static_cast<usize>(ListSize));
    i32 const Filled = ::proc_pidinfo(
        static_cast<i32>(Pid), PROC_PIDLISTFDS, 0, Buffer.data(), ListSize);
    if (Filled <= 0) {
        return 0;
    }
    auto const* Fds = reinterpret_cast<proc_fdinfo const*>(Buffer.data());
    usize const Count = static_cast<usize>(Filled) / sizeof(proc_fdinfo);
    u32 Sockets = 0;
    for (usize I = 0; I < Count; ++I) {
        if (Fds[I].proc_fdtype != PROX_FDTYPE_SOCKET) {
            continue;
        }
        struct socket_fdinfo Info {};
        if (::proc_pidfdinfo(static_cast<i32>(Pid), Fds[I].proc_fd,
                             PROC_PIDFDSOCKETINFO, &Info, sizeof(Info)) > 0) {
            if (Info.psi.soi_kind == SOCKINFO_IN || Info.psi.soi_kind == SOCKINFO_TCP) {
                ++Sockets;
            }
        }
    }
    return Sockets;
}

} // namespace

std::expected<process_counters, platform_error> readProcessCounters(process_id Pid) {
    process_counters Counters;

    struct proc_taskinfo Task {};
    if (::proc_pidinfo(static_cast<i32>(Pid), PROC_PIDTASKINFO, 0, &Task, sizeof(Task))
        <= 0) {
        return std::unexpected(
            platform_error{errno != 0 ? errno : ESRCH, "进程不存在或利用率查询失败"});
    }
    Counters.CpuTimeNs = static_cast<u64>(Task.pti_total_user)
                       + static_cast<u64>(Task.pti_total_system);
    Counters.ResidentBytes = Task.pti_resident_size;
    Counters.VirtualBytes = Task.pti_virtual_size;
    Counters.SocketCount = countOpenSockets(Pid);

    // 每进程网络字节: 无公开接口
    Counters.NetBytesSent = -1;
    Counters.NetBytesReceived = -1;
    return Counters;
}

std::expected<system_counters, platform_error> readSystemCounters() {
    system_counters Counters;

    // CPU: HOST_CPU_LOAD_INFO 的 tick 计数(开机累计), 双采样比值
    host_cpu_load_info_data_t CpuInfo {};
    mach_msg_type_number_t Count = HOST_CPU_LOAD_INFO_COUNT;
    if (::host_statistics64(mach_host_self(), HOST_CPU_LOAD_INFO,
                            reinterpret_cast<host_info64_t>(&CpuInfo), &Count)
        != KERN_SUCCESS) {
        return std::unexpected(platform_error{0, "host_statistics64 读取 CPU 负载失败"});
    }
    u64 const Busy = static_cast<u64>(CpuInfo.cpu_ticks[CPU_STATE_USER])
                   + static_cast<u64>(CpuInfo.cpu_ticks[CPU_STATE_SYSTEM])
                   + static_cast<u64>(CpuInfo.cpu_ticks[CPU_STATE_NICE]);
    Counters.CpuBusyTicks = Busy;
    Counters.CpuTotalTicks = Busy + static_cast<u64>(CpuInfo.cpu_ticks[CPU_STATE_IDLE]);

    // 内存: 总量 hw.memsize; 可用 ≈ free + inactive + speculative
    u64 TotalMemory = 0;
    size_t Size = sizeof(TotalMemory);
    (void)::sysctlbyname("hw.memsize", &TotalMemory, &Size, nullptr, 0);
    Counters.TotalMemoryBytes = TotalMemory;

    vm_statistics64_data_t VmInfo {};
    Count = HOST_VM_INFO64_COUNT;
    if (::host_statistics64(mach_host_self(), HOST_VM_INFO64,
                            reinterpret_cast<host_info64_t>(&VmInfo), &Count)
        == KERN_SUCCESS) {
        vm_size_t PageSize = 4096;
        ::host_page_size(mach_host_self(), &PageSize);
        u64 const AvailablePages = static_cast<u64>(VmInfo.free_count)
                                 + static_cast<u64>(VmInfo.inactive_count)
                                 + static_cast<u64>(VmInfo.speculative_count);
        Counters.AvailableMemoryBytes = AvailablePages * static_cast<u64>(PageSize);
    }

    // 网络: NET_RT_IFLIST2 逐个接口累加非回环字节
    i32 Mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
    Size = 0;
    if (::sysctl(Mib, 6, nullptr, &Size, nullptr, 0) == 0 && Size > 0) {
        foundation::dynamic_array<u8> Buffer(Size);
        if (::sysctl(Mib, 6, Buffer.data(), &Size, nullptr, 0) == 0) {
            char* Cursor = reinterpret_cast<char*>(Buffer.data());
            char* const End = Cursor + Size;
            while (Cursor + sizeof(if_msghdr2) <= End) {
                auto const* Message = reinterpret_cast<if_msghdr2 const*>(Cursor);
                if (Message->ifm_type == RTM_IFINFO2
                    && (Message->ifm_flags & IFF_LOOPBACK) == 0) {
                    Counters.NetBytesReceived += Message->ifm_data.ifi_ibytes;
                    Counters.NetBytesSent += Message->ifm_data.ifi_obytes;
                }
                if (Message->ifm_msglen == 0) {
                    break; // 防御: 避免游标不再推进
                }
                Cursor += Message->ifm_msglen;
            }
        }
    }
    return Counters;
}

} // namespace pebble::infra::platform::impl

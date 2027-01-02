// win32/sampling.cpp —— Windows 利用率计数器后端.
//
// 实现要点:
//   * 进程: GetProcessTimes(CPU, 100ns 刻度) + K32GetProcessMemoryInfo
//     (常驻内存); 虚拟地址空间经 NtQueryInformationProcess
//     (ProcessVmCounters), 失败置 0; 套接字数经 GetExtendedTcpTable /
//     GetExtendedUdpTable(按属主 pid 过滤, IPv4+IPv6); 每进程网络字节无
//     公开接口 → 置 -1;
//   * 整机: GetSystemTimes(idle/kernel/user) 双采样比值;
//     GlobalMemoryStatusEx(总量/可用); GetIfTable2 累加非回环接口
//     InOctets/OutOctets.

#include <infrastructure/platform/reality/process/native.hpp>

#include <algorithm>
#include <limits>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/os/win32/win32_support.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <psapi.h>
#include <winternl.h>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "psapi.lib")

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief 目标进程虚拟地址空间(字节): NtQueryInformationProcess
 *        (ProcessVmCounters); 失败返回 0.
 */
usize readVirtualBytes(HANDLE ProcessHandle) {
    using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID,
                                                     ULONG, PULONG);
    auto const NtQueryInformationProcess = reinterpret_cast<NtQueryInformationProcessFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (NtQueryInformationProcess == nullptr) {
        return 0;
    }
    VM_COUNTERS Counters{};
    ULONG Returned = 0;
    // 3 = ProcessVmCounters
    if (NtQueryInformationProcess(ProcessHandle, 3, &Counters, sizeof(Counters),
                                  &Returned) != 0) {
        return 0;
    }
    return Counters.VirtualSize;
}

/**
 * @brief 属主进程的 TCP 套接字数(AF_INET + AF_INET6), 失败计 0.
 */
u32 countOwnerTcpSockets(process_id Pid, ULONG Family) {
    u32 Count = 0;
    ULONG Size = 0;
    ::GetExtendedTcpTable(nullptr, &Size, FALSE, Family,
                          TCP_TABLE_OWNER_PID_ALL, 0);
    if (Size == 0) {
        return 0;
    }
    foundation::dynamic_array<u8> Buffer(Size);
    auto* Table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(Buffer.data());
    if (::GetExtendedTcpTable(Table, &Size, FALSE, Family,
                              TCP_TABLE_OWNER_PID_ALL, 0) != NO_ERROR) {
        return 0;
    }
    for (DWORD I = 0; I < Table->dwNumEntries; ++I) {
        if (Table->table[I].dwOwningPid == static_cast<DWORD>(Pid)) {
            ++Count;
        }
    }
    return Count;
}

/**
 * @brief 属主进程的 UDP 套接字数(AF_INET + AF_INET6), 失败计 0.
 */
u32 countOwnerUdpSockets(process_id Pid, ULONG Family) {
    u32 Count = 0;
    ULONG Size = 0;
    ::GetExtendedUdpTable(nullptr, &Size, FALSE, Family,
                          UDP_TABLE_OWNER_PID, 0);
    if (Size == 0) {
        return 0;
    }
    foundation::dynamic_array<u8> Buffer(Size);
    auto* Table = reinterpret_cast<MIB_UDPTABLE_OWNER_PID*>(Buffer.data());
    if (::GetExtendedUdpTable(Table, &Size, FALSE, Family,
                              UDP_TABLE_OWNER_PID, 0) != NO_ERROR) {
        return 0;
    }
    for (DWORD I = 0; I < Table->dwNumEntries; ++I) {
        if (Table->table[I].dwOwningPid == static_cast<DWORD>(Pid)) {
            ++Count;
        }
    }
    return Count;
}

} // namespace

std::expected<process_counters, platform_error> readProcessCounters(process_id Pid) {
    process_counters Counters;

    HANDLE const Handle = ::OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(Pid));
    if (Handle == nullptr) {
        i32 const Code = static_cast<i32>(::GetLastError());
        if (Code == ERROR_INVALID_PARAMETER) {
            return std::unexpected(platform_error{Code, "进程不存在"});
        }
        return std::unexpected(impl::makeWin32Error(Code, "打开进程失败"));
    }

    FILETIME Creation{};
    FILETIME Exit{};
    FILETIME Kernel{};
    FILETIME User{};
    if (::GetProcessTimes(Handle, &Creation, &Exit, &Kernel, &User)) {
        u64 const Total100Ns = impl::fileTimeToU64(Kernel) + impl::fileTimeToU64(User);
        Counters.CpuTimeNs = Total100Ns * 100; // 100ns → ns
    }

    PROCESS_MEMORY_COUNTERS_EX Memory{};
    Memory.cb = sizeof(Memory);
    if (::K32GetProcessMemoryInfo(
            Handle, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&Memory),
            sizeof(Memory))) {
        Counters.ResidentBytes = Memory.WorkingSetSize;
    }
    Counters.VirtualBytes = readVirtualBytes(Handle);
    ::CloseHandle(Handle);

    Counters.SocketCount = countOwnerTcpSockets(Pid, AF_INET)
                         + countOwnerTcpSockets(Pid, AF_INET6)
                         + countOwnerUdpSockets(Pid, AF_INET)
                         + countOwnerUdpSockets(Pid, AF_INET6);

    // 每进程网络字节: 无公开接口
    Counters.NetBytesSent = -1;
    Counters.NetBytesReceived = -1;
    return Counters;
}

std::expected<system_counters, platform_error> readSystemCounters() {
    system_counters Counters;

    // CPU: GetSystemTimes(FILETIME, 100ns 刻度), busy = kernel+user-idle
    FILETIME Idle{};
    FILETIME Kernel{};
    FILETIME User{};
    if (!::GetSystemTimes(&Idle, &Kernel, &User)) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "系统 CPU 计数读取失败"));
    }
    u64 const KernelTicks = impl::fileTimeToU64(Kernel);
    u64 const UserTicks = impl::fileTimeToU64(User);
    u64 const IdleTicks = impl::fileTimeToU64(Idle);
    Counters.CpuBusyTicks = KernelTicks + UserTicks
                          - std::min(IdleTicks, KernelTicks + UserTicks);
    Counters.CpuTotalTicks = KernelTicks + UserTicks;

    // 内存
    MEMORYSTATUSEX Memory{};
    Memory.dwLength = sizeof(Memory);
    if (::GlobalMemoryStatusEx(&Memory)) {
        Counters.TotalMemoryBytes = Memory.ullTotalPhys;
        Counters.AvailableMemoryBytes = Memory.ullAvailPhys;
    }

    // 网络: 非回环接口 InOctets/OutOctets
    PMIB_IF_TABLE2 Table = nullptr;
    if (::GetIfTable2(&Table) == NO_ERROR && Table != nullptr) {
        for (ULONG I = 0; I < Table->NumEntries; ++I) {
            MIB_IF_ROW2 const& Row = Table->Table[I];
            if (Row.Type == IF_TYPE_SOFTWARE_LOOPBACK) {
                continue;
            }
            Counters.NetBytesReceived += Row.InOctets;
            Counters.NetBytesSent += Row.OutOctets;
        }
        ::FreeMibTable(Table);
    }
    return Counters;
}

} // namespace pebble::infra::platform::impl

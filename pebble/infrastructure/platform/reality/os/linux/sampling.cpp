// linux/sampling.cpp —— Linux 利用率计数器后端.
//
// 实现要点:
//   * 进程: /proc/<pid>/stat(utime+stime, clock tick → ns) + /proc/<pid>/
//     statm(常驻/虚拟); 套接字数经 /proc/<pid>/fd 扫描(fstat 判 S_ISSOCK,
//     无权限时为 0); 每进程网络字节读 /proc/<pid>/net/dev(需 root, 读不
//     到时置 -1);
//   * 整机: /proc/stat 首行(cpu 聚合, jiffies)双采样比值; /proc/meminfo
//     (MemTotal/MemAvailable); /proc/net/dev(排除 lo)累计字节.

#include <infrastructure/platform/reality/process/native.hpp>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief clock tick 计数 → 纳秒(USER_HZ, Linux 恒为 100).
 */
u64 jiffiesToNs(u64 Jiffies) noexcept {
    i64 const Hz = ::sysconf(_SC_CLK_TCK);
    u64 const Divisor = Hz > 0 ? static_cast<u64>(Hz) : 100;
    return Jiffies * 1'000'000'000ull / Divisor;
}

/**
 * @brief 读取 /proc/<pid>/stat 的第 Index 个字段(从 1 计).
 */
std::string readProcStatField(process_id Pid, u32 Index) {
    std::ifstream Stream("/proc/" + std::to_string(Pid) + "/stat");
    std::string Line;
    if (!std::getline(Stream, Line)) {
        return {};
    }
    size_t const CloseParen = Line.rfind(')');
    if (CloseParen == std::string::npos) {
        return {};
    }
    std::istringstream Fields(Line.substr(CloseParen + 2));
    std::string Field;
    i64 const Shift = static_cast<i64>(Index) - 3;
    for (i64 I = 0; I <= Shift; ++I) {
        if (!(Fields >> Field)) {
            return {};
        }
    }
    return Field;
}

/**
 * @brief 打开的网络套接字数: /proc/<pid>/fd 逐个 fstat, S_ISSOCK 计数.
 *        无权限时为 0(尽力而为).
 */
u32 countOpenSockets(process_id Pid) {
    std::string const FdDirectory = "/proc/" + std::to_string(Pid) + "/fd";
    DIR* const Directory = ::opendir(FdDirectory.c_str());
    if (Directory == nullptr) {
        return 0;
    }
    u32 Count = 0;
    struct dirent* Entry = nullptr;
    while ((Entry = ::readdir(Directory)) != nullptr) {
        if (Entry->d_name[0] == '.') {
            continue; // 跳过 . 与 ..
        }
        struct stat FileStat {};
        if (::fstatat(::dirfd(Directory), Entry->d_name, &FileStat, 0) == 0
            && S_ISSOCK(FileStat.st_mode)) {
            ++Count;
        }
    }
    ::closedir(Directory);
    return Count;
}

/**
 * @brief 每进程网络累计字节: /proc/<pid>/net/dev(需 root).
 *        打开失败返回 false(NetBytes* 置 -1).
 */
bool readProcessNetBytes(process_id Pid, i64& OutSent, i64& OutReceived) {
    std::ifstream Stream("/proc/" + std::to_string(Pid) + "/net/dev");
    if (!Stream) {
        return false;
    }
    i64 Sent = 0;
    i64 Received = 0;
    std::string Line;
    std::getline(Stream, Line); // 表头 1
    std::getline(Stream, Line); // 表头 2
    while (std::getline(Stream, Line)) {
        size_t const Colon = Line.find(':');
        if (Colon == std::string::npos) {
            continue;
        }
        std::istringstream Fields(Line.substr(Colon + 1));
        u64 Values[16]{};
        for (u64& Value : Values) {
            if (!(Fields >> Value)) {
                break;
            }
        }
        Received += static_cast<i64>(Values[0]); // rx bytes
        Sent += static_cast<i64>(Values[8]);     // tx bytes
    }
    OutSent = Sent;
    OutReceived = Received;
    return true;
}

/**
 * @brief /proc/meminfo 中某键的字节数(键如 "MemTotal").
 */
usize readMemInfoBytes(char const* Key) {
    std::ifstream Stream("/proc/meminfo");
    std::string Line;
    while (std::getline(Stream, Line)) {
        if (Line.rfind(Key, 0) != 0) {
            continue;
        }
        std::istringstream Fields(Line);
        std::string Label;
        usize Kilobytes = 0;
        Fields >> Label >> Kilobytes;
        return Kilobytes * 1024;
    }
    return 0;
}

} // namespace

std::expected<process_counters, platform_error> readProcessCounters(process_id Pid) {
    process_counters Counters;

    std::string const UTimeField = readProcStatField(Pid, 14);
    std::string const STimeField = readProcStatField(Pid, 15);
    if (UTimeField.empty() || STimeField.empty()) {
        return std::unexpected(
            platform_error{ESRCH, "进程不存在: /proc stat 读取失败"});
    }
    u64 const UTime = std::strtoull(UTimeField.c_str(), nullptr, 10);
    u64 const STime = std::strtoull(STimeField.c_str(), nullptr, 10);
    Counters.CpuTimeNs = jiffiesToNs(UTime + STime);

    // statm: 字段 1 = 虚拟页数, 字段 2 = 常驻页数
    std::ifstream Statm("/proc/" + std::to_string(Pid) + "/statm");
    usize VirtualPages = 0;
    usize ResidentPages = 0;
    if (Statm >> VirtualPages >> ResidentPages) {
        i64 const PageSize = ::sysconf(_SC_PAGESIZE);
        usize const BytesPerPage = PageSize > 0 ? static_cast<usize>(PageSize) : 4096;
        Counters.VirtualBytes = VirtualPages * BytesPerPage;
        Counters.ResidentBytes = ResidentPages * BytesPerPage;
    }

    Counters.SocketCount = countOpenSockets(Pid);

    if (!readProcessNetBytes(Pid, Counters.NetBytesSent, Counters.NetBytesReceived)) {
        Counters.NetBytesSent = -1;
        Counters.NetBytesReceived = -1;
    }
    return Counters;
}

std::expected<system_counters, platform_error> readSystemCounters() {
    system_counters Counters;

    // /proc/stat 首行: cpu user nice system idle iowait irq softirq steal ...
    std::ifstream Stat("/proc/stat");
    std::string Label;
    u64 User = 0, Nice = 0, System = 0, Idle = 0, IoWait = 0;
    u64 Irq = 0, SoftIrq = 0, Steal = 0;
    if (!(Stat >> Label >> User >> Nice >> System >> Idle >> IoWait
                >> Irq >> SoftIrq >> Steal) || Label != "cpu") {
        return std::unexpected(platform_error{0, "/proc/stat 读取失败"});
    }
    u64 const Busy = User + Nice + System + Irq + SoftIrq + Steal;
    Counters.CpuBusyTicks = Busy;
    Counters.CpuTotalTicks = Busy + Idle + IoWait;

    Counters.TotalMemoryBytes = readMemInfoBytes("MemTotal");
    Counters.AvailableMemoryBytes = readMemInfoBytes("MemAvailable");
    if (Counters.AvailableMemoryBytes == 0) {
        // 旧内核无 MemAvailable: 退化为 free + buffers + cached
        Counters.AvailableMemoryBytes = readMemInfoBytes("MemFree")
                                      + readMemInfoBytes("Buffers")
                                      + readMemInfoBytes("Cached");
    }

    // /proc/net/dev: 前两行表头, 之后每行 "iface: rx… tx…", 排除 lo
    std::ifstream NetDev("/proc/net/dev");
    std::string Line;
    std::getline(NetDev, Line);
    std::getline(NetDev, Line);
    while (std::getline(NetDev, Line)) {
        size_t const Colon = Line.find(':');
        if (Colon == std::string::npos) {
            continue;
        }
        std::string const Interface = Line.substr(0, Colon);
        if (Interface.find("lo") == 0) {
            continue;
        }
        std::istringstream Fields(Line.substr(Colon + 1));
        u64 Values[16]{};
        for (u64& Value : Values) {
            if (!(Fields >> Value)) {
                break;
            }
        }
        Counters.NetBytesReceived += Values[0]; // rx bytes
        Counters.NetBytesSent += Values[8];     // tx bytes
    }
    return Counters;
}

} // namespace pebble::infra::platform::impl

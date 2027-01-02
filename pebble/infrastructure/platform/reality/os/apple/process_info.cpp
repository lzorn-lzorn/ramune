// apple/process_info.cpp —— macOS 进程元信息后端.
//
// 实现要点:
//   * 查询: proc_pidinfo(PROC_PIDTBSDINFO) 给出 pid/ppid/名称/启动时间/
//     状态/nice, PROC_PIDTASKINFO 给出线程数; 路径经 proc_pidpath;
//     命令行经 sysctl(KERN_PROCARGS2); 子进程数经 KERN_PROC_ALL 扫描
//     (macOS 无直接的子进程列表接口);
//   * 枚举: sysctl(KERN_PROC_ALL);
//   * 存活探测: kill(pid, 0), EPERM 视为存在(无权限进程).

#include <infrastructure/platform/reality/process/native.hpp>

#include <cerrno>
#include <cstring>
#include <limits>

#include <libproc.h>
#include <signal.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief 直接子进程数: KERN_PROC_ALL 扫描 e_ppid 匹配计数(无权限时为 0).
 */
u64 readChildCount(process_id Pid) {
    i32 Mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t Size = 0;
    if (::sysctl(Mib, 4, nullptr, &Size, nullptr, 0) != 0 || Size == 0) {
        return 0;
    }
    foundation::dynamic_array<u8> Buffer(Size);
    for (i32 Attempt = 0; Attempt < 3; ++Attempt) {
        if (::sysctl(Mib, 4, Buffer.data(), &Size, nullptr, 0) == 0) {
            break;
        }
        if (errno != ENOMEM) {
            return 0;
        }
        Size *= 2;
        Buffer.resize(Size);
    }
    auto const* Processes = reinterpret_cast<kinfo_proc const*>(Buffer.data());
    usize const Count = Size / sizeof(kinfo_proc);
    u64 Children = 0;
    for (usize I = 0; I < Count; ++I) {
        if (Processes[I].kp_eproc.e_ppid == static_cast<pid_t>(Pid)
            && Processes[I].kp_proc.p_pid != static_cast<pid_t>(Pid)) {
            ++Children;
        }
    }
    return Children;
}

} // namespace

std::expected<process_info, platform_error> queryNativeProcessInfo(process_id Pid) {
    process_info Info;
    Info.Pid = Pid;

    struct proc_bsdinfo Bsd {};
    i32 const BsdLength = ::proc_pidinfo(
        static_cast<i32>(Pid), PROC_PIDTBSDINFO, 0, &Bsd, sizeof(Bsd));
    if (BsdLength <= 0) {
        return std::unexpected(
            platform_error{errno != 0 ? errno : ESRCH, "进程不存在或查询失败"});
    }
    Info.Pid = static_cast<process_id>(Bsd.pbi_pid);
    Info.ParentPid = static_cast<process_id>(Bsd.pbi_ppid);
    Info.Name = Bsd.pbi_comm;
    Info.StartTime = static_cast<u64>(Bsd.pbi_start_tvsec);
    Info.IsZombie = Bsd.pbi_status == SZOMB;
    Info.IsRunning = Bsd.pbi_status != SZOMB;
    Info.Priority = static_cast<i32>(Bsd.pbi_nice);

    struct proc_taskinfo Task {};
    if (::proc_pidinfo(static_cast<i32>(Pid), PROC_PIDTASKINFO, 0, &Task, sizeof(Task))
        > 0) {
        Info.ThreadCount = static_cast<u32>(Task.pti_threadnum);
    }
    Info.ChildCount = readChildCount(Pid);

    char PathBuffer[PROC_PIDPATHINFO_MAXSIZE]{};
    if (::proc_pidpath(static_cast<i32>(Pid), PathBuffer, sizeof(PathBuffer)) > 0) {
        Info.ImagePath = PathBuffer;
    }

    // 命令行: sysctl KERN_PROCARGS2, 布局 [argc:i32][exec:NUL][args...]
    i32 Mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<i32>(Pid)};
    size_t Size = 0;
    if (::sysctl(Mib, 3, nullptr, &Size, nullptr, 0) == 0 && Size > 0) {
        foundation::dynamic_array<char> Buffer(Size);
        if (::sysctl(Mib, 3, Buffer.data(), &Size, nullptr, 0) == 0) {
            i32 Argc = 0;
            std::memcpy(&Argc, Buffer.data(), sizeof(Argc));
            char const* Ptr = Buffer.data() + sizeof(Argc);
            char const* End = Buffer.data() + Size;
            for (i32 I = 0; I < Argc && Ptr < End; ++I) {
                std::string Argument(Ptr);
                if (!Argument.empty()) {
                    if (!Info.CommandLine.empty()) {
                        Info.CommandLine.push_back(' ');
                    }
                    Info.CommandLine += Argument;
                }
                Ptr += Argument.size() + 1;
            }
        }
    }
    return Info;
}

std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateNativeProcesses() {
    foundation::dynamic_array<process_info> Result;
    i32 Mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t Size = 0;
    if (::sysctl(Mib, 4, nullptr, &Size, nullptr, 0) != 0 || Size == 0) {
        return std::unexpected(impl::makePosixError(errno, "进程表查询失败"));
    }
    foundation::dynamic_array<u8> Buffer(Size);
    for (i32 Attempt = 0; Attempt < 3; ++Attempt) {
        if (::sysctl(Mib, 4, Buffer.data(), &Size, nullptr, 0) == 0) {
            break;
        }
        if (errno != ENOMEM) {
            return std::unexpected(impl::makePosixError(errno, "进程表查询失败"));
        }
        Size *= 2;
        Buffer.resize(Size);
    }
    auto const* Processes = reinterpret_cast<kinfo_proc const*>(Buffer.data());
    usize const Count = Size / sizeof(kinfo_proc);
    Result.reserve(Count);
    for (usize I = 0; I < Count; ++I) {
        process_info Info;
        Info.Pid = static_cast<process_id>(Processes[I].kp_proc.p_pid);
        Info.ParentPid = static_cast<process_id>(Processes[I].kp_eproc.e_ppid);
        Info.Name = Processes[I].kp_proc.p_comm;
        Info.IsRunning = Processes[I].kp_proc.p_stat != SZOMB;
        Info.IsZombie = Processes[I].kp_proc.p_stat == SZOMB;
        Result.append(std::move(Info));
    }
    return Result;
}

bool isNativeProcessRunning(process_id Pid) noexcept {
    if (Pid == InvalidProcessId || Pid > static_cast<process_id>(std::numeric_limits<pid_t>::max())) {
        return false;
    }
    if (::kill(static_cast<pid_t>(Pid), 0) == 0) {
        return true; // 含僵尸
    }
    return errno == EPERM; // 进程存在但无权限
}

} // namespace pebble::infra::platform::impl

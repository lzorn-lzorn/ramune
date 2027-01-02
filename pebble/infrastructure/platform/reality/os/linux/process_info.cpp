// linux/process_info.cpp —— Linux 进程元信息后端.
//
// 实现要点:
//   * 查询: 读 /proc/<pid>/{stat,cmdline,exe}(名称/状态/ppid/nice/线程数/
//     启动时间), 子进程数读 /proc/<pid>/task/<pid>/children;
//   * 枚举: 扫 /proc 数字目录逐项查询;
//   * 存活探测: kill(pid, 0), EPERM 视为存在(无权限进程).

#include <infrastructure/platform/reality/process/native.hpp>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

#include <dirent.h>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief 读取 /proc/<pid>/stat 的第 Index 个字段(从 1 计, 按 man proc 布局).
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
    // 现在 Fields 的字段 1 = stat 整体字段 3(state)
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
 * @brief 读取文本文件全部内容(空表示不存在或读取失败).
 */
std::string readTextFile(std::string const& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    if (!Stream) {
        return {};
    }
    std::ostringstream Buffer;
    Buffer << Stream.rdbuf();
    return Buffer.str();
}

/**
 * @brief 直接子进程数: /proc/<pid>/task/<pid>/children 的空白分隔条目数
 *        (内核 3.5+; 读不到时为 0).
 */
u64 readChildCount(process_id Pid) {
    std::string const Children = readTextFile(
        "/proc/" + std::to_string(Pid) + "/task/" + std::to_string(Pid) + "/children");
    if (Children.empty()) {
        return 0;
    }
    std::istringstream Fields(Children);
    u64 Count = 0;
    std::string Child;
    while (Fields >> Child) {
        ++Count;
    }
    return Count;
}

} // namespace

std::expected<process_info, platform_error> queryNativeProcessInfo(process_id Pid) {
    process_info Info;
    Info.Pid = Pid;

    std::string const Stat = readTextFile("/proc/" + std::to_string(Pid) + "/stat");
    if (Stat.empty()) {
        return std::unexpected(
            platform_error{ESRCH, "进程不存在: /proc 条目读取失败"});
    }
    size_t const OpenParen = Stat.find('(');
    size_t const CloseParen = Stat.rfind(')');
    if (OpenParen == std::string::npos || CloseParen == std::string::npos
        || CloseParen <= OpenParen) {
        return std::unexpected(platform_error{0, "/proc stat 格式异常"});
    }
    Info.Name = Stat.substr(OpenParen + 1, CloseParen - OpenParen - 1);

    std::istringstream Fields(Stat.substr(CloseParen + 2));
    char State = 0;
    i64 Ppid = 0;
    i64 Pgrp = 0;
    i64 Session = 0;
    i64 Tty = 0;
    i64 Tpgid = 0;
    u64 Flags = 0;
    u64 MinFlt = 0;
    u64 CMinFlt = 0;
    u64 MajFlt = 0;
    u64 CMajFlt = 0;
    u64 UTime = 0;
    u64 STime = 0;
    i64 CUTime = 0;
    i64 CSTime = 0;
    i64 Priority = 0;
    i64 Nice = 0;
    i64 NumThreads = 0;
    i64 ItReal = 0;
    u64 StartTime = 0;
    if (!(Fields >> State >> Ppid >> Pgrp >> Session >> Tty >> Tpgid >> Flags
               >> MinFlt >> CMinFlt >> MajFlt >> CMajFlt >> UTime >> STime
               >> CUTime >> CSTime >> Priority >> Nice >> NumThreads >> ItReal
               >> StartTime)) {
        return std::unexpected(platform_error{0, "/proc stat 字段不足"});
    }
    Info.ParentPid = static_cast<process_id>(Ppid);
    Info.IsZombie = State == 'Z';
    Info.IsRunning = State != 'Z' && State != 'X';
    Info.Priority = static_cast<i32>(Nice);
    Info.ThreadCount = static_cast<u32>(NumThreads);
    Info.StartTime = StartTime;
    Info.ChildCount = readChildCount(Pid);

    std::string CommandLine = readTextFile("/proc/" + std::to_string(Pid) + "/cmdline");
    for (char& Character : CommandLine) {
        if (Character == '\0') {
            Character = ' ';
        }
    }
    while (!CommandLine.empty() && CommandLine.back() == ' ') {
        CommandLine.pop_back();
    }
    Info.CommandLine = std::move(CommandLine);

    // readlink /proc/<pid>/exe → 完整路径
    foundation::dynamic_array<char> PathBuffer(PATH_MAX);
    ssize_t const Length = ::readlink(
        ("/proc/" + std::to_string(Pid) + "/exe").c_str(),
        PathBuffer.data(), PathBuffer.size() - 1);
    if (Length > 0) {
        Info.ImagePath.assign(PathBuffer.data(), static_cast<usize>(Length));
    }
    return Info;
}

std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateNativeProcesses() {
    foundation::dynamic_array<process_info> Result;
    DIR* const Directory = ::opendir("/proc");
    if (Directory == nullptr) {
        return std::unexpected(impl::makePosixError(errno, "打开 /proc 失败"));
    }
    struct dirent* Entry = nullptr;
    while ((Entry = ::readdir(Directory)) != nullptr) {
        if (Entry->d_name[0] < '0' || Entry->d_name[0] > '9') {
            continue;
        }
        char* End = nullptr;
        long const Candidate = std::strtol(Entry->d_name, &End, 10);
        if (End == nullptr || *End != '\0' || Candidate <= 0) {
            continue;
        }
        auto Info = queryNativeProcessInfo(static_cast<process_id>(Candidate));
        if (Info) {
            Result.append(std::move(*Info));
        }
        // 查询失败的进程(已退出/权限不足)直接跳过
    }
    ::closedir(Directory);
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

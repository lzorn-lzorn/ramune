// linux/process.cpp —— Linux 进程后端.
//
// 实现要点:
//   * spawn 经 posix_spawn: 管道子端 dup2 至标准流(管道两端均 CLOEXEC,
//     子进程 exec 后自然关闭多余副本); 子进程信号掩码复位、SIGPIPE 恢复
//     默认处置; Detached → POSIX_SPAWN_SETSID; NewProcessGroup → setpgroup(0);
//   * wait 用 waitpid(WNOHANG) 轮询(可移植; 不依赖 pidfd), 退出结果缓存,
//     重复 wait/tryWait 幂等;
//   * killTree: NewProcessGroup 时整组信号; 否则扫 /proc 建父子表后按
//     深度强杀;
//   * 查询: 读 /proc/<pid>/{stat,statm,cmdline,exe}.
//
// 注意: spawn/wait/terminate/killTree 的公共 POSIX 逻辑与
// apple/process.cpp 保持一致, 修改时请两边同步.

#if defined(__GLIBC__)
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE // posix_spawn_file_actions_addchdir_np / POSIX_SPAWN_CLOEXEC_DEFAULT
#  endif
#endif

#include <infrastructure/platform/os/process.hpp>

#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

#include <dirent.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <foundation/common.hpp>
#include <infrastructure/platform/os/posix_support.hpp>

extern char** environ;

namespace pebble::infra::platform {

class process::platform_related_process {
public:
    pid_t Pid{-1};
    bool Detached{false};
    bool NewProcessGroup{false};
    mutable std::optional<exit_status> LastExit; // waitpid 回收后缓存, isRunning 可写
};

namespace {

/**
 * @brief waitpid 状态 → exit_status.
 */
exit_status decodeWaitStatus(i32 Status) noexcept {
    if (WIFEXITED(Status)) {
        return exit_status{EProcessState::Exited, WEXITSTATUS(Status)};
    }
    if (WIFSIGNALED(Status)) {
        return exit_status{EProcessState::Signaled, WTERMSIG(Status)};
    }
    if (WIFSTOPPED(Status)) {
        return exit_status{EProcessState::Stopped, WSTOPSIG(Status)};
    }
    return exit_status{EProcessState::Unknown, 0};
}

/**
 * @brief 读取 /proc/<pid>/stat 的第 Index 个字段(从 1 计, 按 man proc 布局).
 */
std::string readProcStatField(pid_t Pid, u32 Index) {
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
 * @brief 扫 /proc 各 stat 的 ppid 字段, BFS 收集全部后代.
 */
foundation::dynamic_array<pid_t> collectDescendants(pid_t Root) {
    foundation::dynamic_array<pid_t> Result;
    DIR* const Directory = ::opendir("/proc");
    if (Directory == nullptr) {
        return Result;
    }
    struct dirent* Entry = nullptr;
    while ((Entry = ::readdir(Directory)) != nullptr) {
        if (Entry->d_name[0] < '0' || Entry->d_name[0] > '9') {
            continue; // 只关心纯数字目录
        }
        char* End = nullptr;
        long const Candidate = std::strtol(Entry->d_name, &End, 10);
        if (End == nullptr || *End != '\0' || Candidate <= 0) {
            continue;
        }
        std::string const ParentField = readProcStatField(
            static_cast<pid_t>(Candidate), 4);
        if (!ParentField.empty() && std::strtol(ParentField.c_str(), nullptr, 10) == Root) {
            Result.append(static_cast<pid_t>(Candidate));
            foundation::dynamic_array<pid_t> const Deeper =
                collectDescendants(static_cast<pid_t>(Candidate));
            Result.append(Deeper.begin(), Deeper.end());
        }
    }
    ::closedir(Directory);
    return Result;
}

} // namespace

process::process() noexcept = default;
process::~process() = default;
process::process(process&& Other) noexcept = default;
process& process::operator=(process&& Other) noexcept = default;

std::expected<process, platform_error> process::spawn(spawn_spec const& Spec) {
    if (Spec.Executable.empty()) {
        return std::unexpected(platform_error{EINVAL, "可执行文件路径为空"});
    }

    posix_spawn_file_actions_t Actions;
    if (::posix_spawn_file_actions_init(&Actions) != 0) {
        return std::unexpected(impl::makePosixError(errno, "file_actions 初始化失败"));
    }
    struct actions_guard {
        posix_spawn_file_actions_t* Ptr;
        ~actions_guard() { ::posix_spawn_file_actions_destroy(Ptr); }
    } GuardActions{&Actions};

    auto FailActions = [&](i32 Code, std::string_view Prefix) {
        return std::unexpected(impl::makePosixError(Code, Prefix));
    };

    // 管道子端 dup2 至标准流; 两端 fd 均 CLOEXEC, exec 后多余副本自动关闭
    if (Spec.StandardInput != nullptr) {
        if (::posix_spawn_file_actions_adddup2(
                &Actions, static_cast<i32>(Spec.StandardInput->obtainNativeReadHandle()),
                STDIN_FILENO) != 0) {
            return FailActions(errno, "标准输入重定向失败");
        }
    }
    if (Spec.StandardOutput != nullptr) {
        if (::posix_spawn_file_actions_adddup2(
                &Actions, static_cast<i32>(Spec.StandardOutput->obtainNativeWriteHandle()),
                STDOUT_FILENO) != 0) {
            return FailActions(errno, "标准输出重定向失败");
        }
    }
    if (Spec.StandardError != nullptr) {
        if (::posix_spawn_file_actions_adddup2(
                &Actions, static_cast<i32>(Spec.StandardError->obtainNativeWriteHandle()),
                STDERR_FILENO) != 0) {
            return FailActions(errno, "标准错误重定向失败");
        }
    }

    if (Spec.WorkingDirectory) {
#if defined(__GLIBC__)
        bool const HasChdir = __GLIBC_PREREQ(2, 29);
#else
        bool const HasChdir = false; // musl 等: 保守关闭, 走错误路径
#endif
        if (!HasChdir) {
            return FailActions(ENOTSUP, "此平台不支持 spawn 工作目录");
        }
        if (::posix_spawn_file_actions_addchdir_np(
                &Actions, Spec.WorkingDirectory->c_str()) != 0) {
            return FailActions(errno, "工作目录设置失败");
        }
    }

    // argv: 注意遍历 CommandTokens(自身存储), 而非 char* 数组本身
    // (原实现遍历 Argv 同时向 Argv 追加, 属参数名遮蔽事故)
    foundation::dynamic_array<std::string> CommandTokens;
    CommandTokens.reserve(Spec.Arguments.size() + 1);
    CommandTokens.append(Spec.Executable);
    CommandTokens.append(Spec.Arguments.begin(), Spec.Arguments.end());
    foundation::dynamic_array<char*> Argv;
    Argv.reserve(CommandTokens.size() + 1);
    for (std::string& Token : CommandTokens) {
        Argv.append(Token.data());
    }
    Argv.append(nullptr);

    foundation::dynamic_array<std::string> EnvironmentStorage;
    foundation::dynamic_array<char*> EnvironmentPointers;
    if (Spec.Environment) {
        EnvironmentStorage.reserve(Spec.Environment->size());
        for (auto const& [Key, Value] : *Spec.Environment) {
            EnvironmentStorage.append(Key + "=" + Value);
        }
        for (std::string& Entry : EnvironmentStorage) {
            EnvironmentPointers.append(Entry.data());
        }
        EnvironmentPointers.append(nullptr);
    }
    char* const* EnvironmentPtr = Spec.Environment ? EnvironmentPointers.data() : environ;

    posix_spawnattr_t Attr;
    if (::posix_spawnattr_init(&Attr) != 0) {
        return FailActions(errno, "spawn 属性初始化失败");
    }
    struct attr_guard {
        posix_spawnattr_t* Ptr;
        ~attr_guard() { ::posix_spawnattr_destroy(Ptr); }
    } GuardAttr{&Attr};

    // 子进程信号掩码复位 + SIGPIPE 恢复默认处置(父进程可能屏蔽/忽略过)
    sigset_t EmptySet;
    ::sigemptyset(&EmptySet);
    (void)::posix_spawnattr_setsigmask(&Attr, &EmptySet);
    sigset_t DefaultSet;
    ::sigemptyset(&DefaultSet);
    ::sigaddset(&DefaultSet, SIGPIPE);
    (void)::posix_spawnattr_setsigdefault(&Attr, &DefaultSet);

    if (Spec.NewProcessGroup) {
        if (::posix_spawnattr_setpgroup(&Attr, 0) != 0) {
            return FailActions(errno, "进程组设置失败");
        }
    }

    short Flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
    Flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    if (Spec.Detached) {
        Flags |= POSIX_SPAWN_SETSID;
    }
    if (::posix_spawnattr_setflags(&Attr, Flags) != 0) {
        return FailActions(errno, "spawn 属性标志设置失败");
    }

    pid_t ChildPid = -1;
    i32 const SpawnError = ::posix_spawnp(
        &ChildPid, Spec.Executable.c_str(), &Actions, &Attr, Argv.data(), EnvironmentPtr);
    if (SpawnError != 0) {
        std::string What = "进程创建失败: ";
        What += Spec.Executable;
        return std::unexpected(
            platform_error{SpawnError, What + ": " + std::strerror(SpawnError)});
    }

    // 子进程端管道副本由 spawn 负责在父进程侧关闭, 否则对端读不到 EOF
    if (Spec.StandardInput != nullptr) {
        Spec.StandardInput->closeReadEnd();
    }
    if (Spec.StandardOutput != nullptr) {
        Spec.StandardOutput->closeWriteEnd();
    }
    if (Spec.StandardError != nullptr) {
        Spec.StandardError->closeWriteEnd();
    }

    process Result;
    Result.ProcessState = std::make_unique<platform_related_process>();
    Result.ProcessState->Pid = ChildPid;
    Result.ProcessState->Detached = Spec.Detached;
    Result.ProcessState->NewProcessGroup = Spec.NewProcessGroup;
    return Result;
}

std::expected<std::optional<exit_status>, platform_error> process::tryWait() {
    if (!ProcessState || ProcessState->Pid < 0) {
        return std::unexpected(platform_error{EINVAL, "进程对象未持有有效进程"});
    }
    for (;;) {
        i32 Status = 0;
        pid_t const Result = ::waitpid(ProcessState->Pid, &Status, WNOHANG);
        if (Result == ProcessState->Pid) {
            exit_status const Exit = decodeWaitStatus(Status);
            ProcessState->LastExit = Exit;
            return Exit;
        }
        if (Result == 0) {
            return std::nullopt;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == ECHILD) {
            if (ProcessState->LastExit) {
                return *ProcessState->LastExit;
            }
            return std::unexpected(
                platform_error{ECHILD, "进程已被其他代码回收且无退出信息"});
        }
        return std::unexpected(impl::makePosixError(errno, "等待进程失败"));
    }
}

std::expected<exit_status, platform_error> process::wait(u64 TimeoutMilliseconds) {
    auto const Begin = std::chrono::steady_clock::now();
    for (;;) {
        auto Attempt = tryWait();
        if (!Attempt) {
            return std::unexpected(std::move(Attempt.error()));
        }
        if (*Attempt) {
            return **Attempt;
        }
        if (TimeoutMilliseconds != InfiniteTimeoutMilliseconds) {
            auto const Elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - Begin).count();
            if (Elapsed >= static_cast<i64>(TimeoutMilliseconds)) {
                return std::unexpected(platform_error{ETIMEDOUT, "等待进程退出超时"});
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool process::terminate(bool IsForce) {
    if (!ProcessState || ProcessState->Pid < 0) {
        return false;
    }
    if (!IsForce) {
        // 先礼后兵: SIGTERM 给 3 秒清理窗口
        if (::kill(ProcessState->Pid, SIGTERM) != 0) {
            return false;
        }
        auto Waited = wait(3000);
        if (Waited) {
            return true;
        }
    }
    return ::kill(ProcessState->Pid, SIGKILL) == 0;
}

bool process::kill() noexcept {
    return terminate(true);
}

bool process::killTree() {
    if (!ProcessState || ProcessState->Pid < 0) {
        return false;
    }
    if (ProcessState->NewProcessGroup) {
        // 整组广播: 后代与根同组(未自建进程组的后代继承本组)
        ::kill(-ProcessState->Pid, SIGTERM);
        auto Waited = wait(3000);
        if (Waited) {
            return true;
        }
        ::kill(-ProcessState->Pid, SIGKILL);
        return true; // 信号已发出; 孙代是否死亡由调用方用 isProcessRunning 复核
    }

    foundation::dynamic_array<pid_t> const Descendants = collectDescendants(ProcessState->Pid);
    // 深度优先: 最深层先杀
    for (usize I = Descendants.size(); I-- > 0;) {
        ::kill(Descendants[I], SIGKILL);
    }
    return terminate(true);
}

process_id process::pid() const noexcept {
    if (!ProcessState || ProcessState->Pid < 0) {
        return InvalidProcessId;
    }
    return static_cast<process_id>(ProcessState->Pid);
}

bool process::isRunning() const {
    if (!ProcessState || ProcessState->Pid < 0) {
        return false;
    }
    i32 Status = 0;
    pid_t const Result = ::waitpid(ProcessState->Pid, &Status, WNOHANG);
    if (Result == ProcessState->Pid) {
        ProcessState->LastExit = decodeWaitStatus(Status); // 顺手回收僵尸
        return false;
    }
    if (Result == 0) {
        return true;
    }
    return false; // ECHILD 已被回收, 或其他错误 → 视为已退出
}

std::expected<process_info, platform_error> process::query() const {
    return queryProcessInfo(pid());
}

// ---- 进程信息查询 -------------------------------------------------------------

std::expected<process_info, platform_error> queryProcessInfo(process_id Pid) {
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
    i64 const TicksPerSecond = ::sysconf(_SC_CLK_TCK);
    if (TicksPerSecond > 0) {
        Info.CpuSeconds = static_cast<f64>(UTime + STime)
                        / static_cast<f64>(TicksPerSecond);
    }
    Info.StartTime = StartTime;
    Info.ThreadCount = static_cast<u32>(NumThreads);

    std::istringstream StatmFields(
        readTextFile("/proc/" + std::to_string(Pid) + "/statm"));
    i64 VirtualSize = 0;
    i64 ResidentPages = 0;
    StatmFields >> VirtualSize >> ResidentPages;
    i64 const PageSize = ::sysconf(_SC_PAGESIZE);
    if (ResidentPages > 0 && PageSize > 0) {
        Info.ResidentBytes = static_cast<usize>(ResidentPages) * static_cast<usize>(PageSize);
    }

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
enumerateProcesses() {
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
        auto Info = queryProcessInfo(static_cast<process_id>(Candidate));
        if (Info) {
            Result.append(std::move(*Info));
        }
        // 查询失败的进程(已退出/权限不足)直接跳过
    }
    ::closedir(Directory);
    return Result;
}

bool isProcessRunning(process_id Pid) noexcept {
    if (Pid == InvalidProcessId || Pid > static_cast<process_id>(std::numeric_limits<pid_t>::max())) {
        return false;
    }
    if (::kill(static_cast<pid_t>(Pid), 0) == 0) {
        return true; // 含僵尸
    }
    return errno == EPERM; // 进程存在但无权限
}

process_id selfProcessId() noexcept {
    return static_cast<process_id>(::getpid());
}

std::expected<io_result, platform_error> readStandardInputNonBlocking(
    std::span<std::byte> Buffer) {
    for (;;) {
        ssize_t const Read = ::read(STDIN_FILENO, Buffer.data(), Buffer.size());
        if (Read > 0) {
            return io_result{static_cast<usize>(Read), false, false};
        }
        if (Read == 0) {
            return io_result{0, false, true};   // EOF: 写端全关
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return io_result{0, true, false};
        }
        return std::unexpected(impl::makePosixError(errno, "标准输入读取失败"));
    }
}

bool armParentDeathSignal() noexcept {
    return ::prctl(PR_SET_PDEATHSIG, SIGTERM) == 0;
}

} // namespace pebble::infra::platform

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
//   * 元信息保存在进程对象自身(基类进程树节点), spawn 时定格出生快照
//     并挂入进程树(impl::adoptChild).
//
// 注意: spawn/wait/terminate/killTree 的公共 POSIX 逻辑与
// apple/process.cpp 保持一致, 修改时请两边同步.

#if defined(__GLIBC__)
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE // posix_spawn_file_actions_addchdir_np / POSIX_SPAWN_CLOEXEC_DEFAULT
#  endif
#endif

#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/platform/reality/process/process_tree.hpp>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

#include <dirent.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

extern char** environ;

namespace pebble::infra::platform {

class process::platform_related_process : public impl::process_tree_node {
public:
    bool Detached{false};
    bool NewProcessGroup{false};
    mutable std::optional<exit_status> LastExit; // waitpid 回收后缓存, isRunning 可写
};

#include <infrastructure/platform/reality/process/process_access.hpp>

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

#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
    // CLOEXEC_DEFAULT 会关闭一切未列入 file_actions 的继承 fd(macOS 实测
    // 连 0/1/2 也关); 未重定向的标准流须显式"钉住"(dup2 自身), 已重定向
    // 的流因列入 actions 而天然保留. 与 apple/process.cpp 保持一致.
    if (Spec.StandardInput == nullptr
        && ::posix_spawn_file_actions_adddup2(&Actions, STDIN_FILENO, STDIN_FILENO) != 0) {
        return FailActions(errno, "标准输入钉住失败");
    }
    if (Spec.StandardOutput == nullptr
        && ::posix_spawn_file_actions_adddup2(&Actions, STDOUT_FILENO, STDOUT_FILENO) != 0) {
        return FailActions(errno, "标准输出钉住失败");
    }
    if (Spec.StandardError == nullptr
        && ::posix_spawn_file_actions_adddup2(&Actions, STDERR_FILENO, STDERR_FILENO) != 0) {
        return FailActions(errno, "标准错误钉住失败");
    }
#endif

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
    Result.ProcessState->Pid = static_cast<process_id>(ChildPid);
    Result.ProcessState->Detached = Spec.Detached;
    Result.ProcessState->NewProcessGroup = Spec.NewProcessGroup;
    impl::adoptChild(*Result.ProcessState, Spec); // 定格出生快照 + 挂进程树
    return Result;
}

std::expected<std::optional<exit_status>, platform_error> process::tryWait() {
    if (!ProcessState || ProcessState->Pid == InvalidProcessId) {
        return std::unexpected(platform_error{EINVAL, "进程对象未持有有效进程"});
    }
    for (;;) {
        i32 Status = 0;
        pid_t const Result = ::waitpid(static_cast<pid_t>(ProcessState->Pid), &Status, WNOHANG);
        if (Result == static_cast<pid_t>(ProcessState->Pid)) {
            exit_status const Exit = decodeWaitStatus(Status);
            ProcessState->LastExit = Exit;
            ProcessState->IsRunning = false; // 树内缓存状态同步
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
    if (!ProcessState || ProcessState->Pid == InvalidProcessId) {
        return false;
    }
    if (!IsForce) {
        // 先礼后兵: SIGTERM 给 3 秒清理窗口
        if (::kill(static_cast<pid_t>(ProcessState->Pid), SIGTERM) != 0) {
            return false;
        }
        auto Waited = wait(3000);
        if (Waited) {
            return true;
        }
    }
    return ::kill(static_cast<pid_t>(ProcessState->Pid), SIGKILL) == 0;
}

bool process::kill() noexcept {
    return terminate(true);
}

bool process::killTree() {
    if (!ProcessState || ProcessState->Pid == InvalidProcessId) {
        return false;
    }
    if (ProcessState->NewProcessGroup) {
        // 整组广播: 后代与根同组(未自建进程组的后代继承本组)
        ::kill(-static_cast<pid_t>(ProcessState->Pid), SIGTERM);
        auto Waited = wait(3000);
        if (Waited) {
            return true;
        }
        ::kill(-static_cast<pid_t>(ProcessState->Pid), SIGKILL);
        return true; // 信号已发出; 孙代是否死亡由调用方用 isProcessRunning 复核
    }

    foundation::dynamic_array<pid_t> const Descendants = collectDescendants(static_cast<pid_t>(ProcessState->Pid));
    // 深度优先: 最深层先杀
    for (usize I = Descendants.size(); I-- > 0;) {
        ::kill(Descendants[I], SIGKILL);
    }
    return terminate(true);
}

process_id process::pid() const noexcept {
    if (!ProcessState || ProcessState->Pid == InvalidProcessId) {
        return InvalidProcessId;
    }
    return ProcessState->Pid;
}

bool process::isRunning() const {
    if (!ProcessState || ProcessState->Pid == InvalidProcessId) {
        return false;
    }
    i32 Status = 0;
    pid_t const Result = ::waitpid(static_cast<pid_t>(ProcessState->Pid), &Status, WNOHANG);
    if (Result == static_cast<pid_t>(ProcessState->Pid)) {
        ProcessState->LastExit = decodeWaitStatus(Status); // 顺手回收僵尸
        ProcessState->IsRunning = false; // 树内缓存状态同步
        return false;
    }
    if (Result == 0) {
        return true;
    }
    return false; // ECHILD 已被回收, 或其他错误 → 视为已退出
}

process_id getSelfProcessId() noexcept {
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



#include <infrastructure/platform/os/os.hpp>
#include <infrastructure/platform/os/process.hpp>
#include <foundation/common.hpp>
#include <foundation/containers/dynamic_array.hpp>

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace pebble::infra::platform{
class [[maybe_unused]] process::platform_related_process {
public:
    pid_t               PId      = {-1};
    bool                IsReaped = {false};
    process_exit_result Exit     = {};

    ~platform_related_process() { /* 不自动 wait 或 kill, 由调用方管理 */ }
};

bool process::spawn(std::string const& ExecutablePath,
    foundation::dynamic_array<std::string> const& Arguments,
    pipe* StdinPipe ,
    pipe* StdoutPipe,
    pipe* StderrPipe) {

    posix_spawn_file_actions_t Actions;
    posix_spawn_file_actions_init(&Actions);

    if (StdinPipe) {
        posix_spawn_file_actions_adddup2(&Actions, static_cast<i32>(StdinPipe->getNativeReadHandle()), STDIN_FILENO);
    }

    if (StdoutPipe) {
        posix_spawn_file_actions_adddup2(&Actions, static_cast<i32>(StdoutPipe->getNativeWriteHandle()), STDOUT_FILENO);
    }

    if (StderrPipe) {
        posix_spawn_file_actions_adddup2(&Actions, static_cast<i32>(StderrPipe->getNativeWriteHandle()), STDERR_FILENO);
    }

    foundation::dynamic_array<char*> Argv;
    Argv.append(const_cast<char*>(ExecutablePath.c_str()));

    for (auto& Arg : Argv) {
        Argv.append(const_cast<char*>(Arg));
    }
    Argv.append(nullptr);

    pid_t PId = -1;
    i32 RC = posix_spawn(&PId, ExecutablePath.c_str(), &Actions, nullptr, Argv.data(), environ);
    posix_spawn_file_actions_destroy(&Actions);

    if (RC != 0) [[unlikely]] {
        return false;
    }
    Process->PId = PId;
    return true;
}

// 阻塞等待进程结束, 超时 (毫秒) 为 0 表示无限等待.
// 返回 true 表示进程已结束, exitInfo 被填充
bool process::wait(process_exit_result const& ExitInfo, u64 Timeout) {
    return true;
}

// 请求终止 (Windows: TerminateProcess; Unix: SIGTERM 默认, force=true 时 SIGKILL)
bool process::terminate(bool IsForce) {
    return true;
}

// 立即强制杀死 (Unix: SIGKILL; Windows: TerminateProcess)
bool process::kill() {
    return true;
}

bool process::isRunning() const {
    return true;
}
u64 process::pid() const noexcept {
    return 0;
}
bool process::query(process_info& outInfo) const {
    return true;
}
}
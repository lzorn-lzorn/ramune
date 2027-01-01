#pragma once

#include <memory>
#include <string>
#include <foundation/common.hpp>
#include <foundation/containers/dynamic_array.hpp>
namespace pebble::infra::platform{

struct process_exit_result {
    bool IsExited { false };
    bool IsSignaled { false };
    i32 ExitCode { 0 };
    i32 TerminationCode { 0 };
};

struct process_info {
    u64 SelfProcessId { 0 };
    u64 ParentProcessId { 0 };
    std::string Name; // 可执行文件名
    bool IsRunning { false };

};

class pipe {
public:
    pipe();
    ~pipe();
    pipe(pipe&&) noexcept;
    pipe& operator=(pipe&&) noexcept;
    pipe(pipe const&) = delete;
    pipe& operator=(pipe const&) = delete;

    static pipe make();

    i32 write(void const* Data, usize Size);
    i32 read(void* Buffer, usize Size);

    void closeWrite() noexcept;
    void closeRead() noexcept;

    std::intptr_t getNativeReadHandle() noexcept;
    std::intptr_t getNativeWriteHandle() noexcept;
private:
    class platform_related_pipe;
    std::unique_ptr<platform_related_pipe> Pipe;
};

class process {
public:
    process();
    ~process();
    process(process&&) noexcept;
    process& operator=(process&&) noexcept;
    process(process const&) = delete;
    process& operator=(process const&) = delete;

    bool spawn(std::string const& ExecutablePath,
        foundation::dynamic_array<std::string> const& Arguments,
        pipe* StdinPipe = nullptr,
        pipe* StdoutPipe = nullptr,
        pipe* StderrPipe = nullptr);

    // 阻塞等待进程结束, 超时 (毫秒) 为 0 表示无限等待.
    // 返回 true 表示进程已结束, exitInfo 被填充
    bool wait(process_exit_result const& ExitInfo, u64 Timeout = 0);

    // 请求终止 (Windows: TerminateProcess; Unix: SIGTERM 默认, force=true 时 SIGKILL)
    bool terminate(bool IsForce = false);

    // 立即强制杀死 (Unix: SIGKILL; Windows: TerminateProcess)
    bool kill();

    bool isRunning() const;
    u64 pid() const noexcept;
    bool query(process_info& outInfo) const;
private:
    class platform_related_process;
    std::unique_ptr<platform_related_process> Process;
};
}
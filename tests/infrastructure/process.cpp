// process.cpp —— 进程创建/终止/等待/管道/查询测试(self-spawn 模式).

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include <infrastructure/platform/reality/process/process_info.hpp>
#include <infrastructure/platform/reality/process/sampling.hpp>
#include <infrastructure/platform/reality/process/process.hpp>
#include <tests/infrastructure/child_main.hpp>

namespace platform = pebble::infra::platform;
namespace foundation = pebble::foundation;
using platform::EProcessState;
using platform::pipe;
using platform::process;
using platform::process_id;
using platform::spawn_spec;

namespace {

/**
 * @brief 以本可执行文件为目标的 spawn_spec 便捷构造.
 */
spawn_spec makeSelfSpec(std::initializer_list<std::string> Arguments) {
    spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = Arguments;
    return Spec;
}

/**
 * @brief 阻塞读管道直至 EOF, 返回全部内容.
 */
std::string drainPipe(platform::pipe& Pipe) {
    std::string Result;
    std::array<std::byte, 256> Buffer{};
    for (;;) {
        auto Read = Pipe.read(Buffer);
        REQUIRE(Read);
        if (Read->IsEof) {
            break;
        }
        Result.append(reinterpret_cast<char const*>(Buffer.data()),
                      Read->Transferred);
    }
    return Result;
}

/**
 * @brief 阻塞读管道直到出现换行, 返回该行(不含换行).
 */
std::string readLine(platform::pipe& Pipe) {
    std::string Result;
    std::array<std::byte, 1> Buffer{};
    for (;;) {
        auto Read = Pipe.read(Buffer);
        REQUIRE(Read);
        if (Read->IsEof) {
            break;
        }
        if (Buffer[0] == std::byte{'\n'}) {
            break;
        }
        Result.push_back(static_cast<char>(Buffer[0]));
    }
    return Result;
}

/**
 * @brief 轮询直到谓词成立或超时.
 */
template <typename PredicateType>
bool pollUntil(PredicateType&& Predicate, std::chrono::milliseconds Timeout) {
    auto const Deadline = std::chrono::steady_clock::now() + Timeout;
    while (std::chrono::steady_clock::now() < Deadline) {
        if (Predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return Predicate();
}

} // namespace

TEST_CASE("process: spawn 与退出码") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--exit", "42"}));
    REQUIRE(Child);
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->State == EProcessState::Exited);
    REQUIRE(Exit->Code == 42);
    REQUIRE_FALSE(Child->isRunning());
}

TEST_CASE("process: spawn 不存在的可执行文件失败") {
    spawn_spec Spec;
    Spec.Executable = "pebble-no-such-executable-definitely";
    auto Child = process::spawn(Spec);
    REQUIRE_FALSE(Child);
    REQUIRE_FALSE(Child.error().What.empty());
}

TEST_CASE("process: stdout 管道与 EOF") {
    auto Stdout = pipe::make();
    REQUIRE(Stdout);
    spawn_spec Spec = makeSelfSpec({"--pebble-child", "--echo", "hello-pipe"});
    Spec.StandardOutput = &*Stdout;

    auto Child = process::spawn(Spec);
    if (!Child) { FAIL(Child.error().What); }
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);

    std::string const Output = drainPipe(*Stdout);
    REQUIRE(Output == "hello-pipe\n");
    REQUIRE_FALSE(Stdout->isWriteEndOpen()); // spawn 已关闭子进程端
}

TEST_CASE("process: stderr 管道") {
    auto StderrPipe = pipe::make();
    REQUIRE(StderrPipe);
    spawn_spec Spec = makeSelfSpec({"--pebble-child", "--stderr", "err-text"});
    Spec.StandardError = &*StderrPipe;

    auto Child = process::spawn(Spec);
    REQUIRE(Child);
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);
    REQUIRE(drainPipe(*StderrPipe) == "err-text\n");
}

TEST_CASE("process: stdin 管道与 closeWriteEnd") {
    auto Stdin = pipe::make();
    REQUIRE(Stdin);
    auto Stdout = pipe::make();
    REQUIRE(Stdout);
    spawn_spec Spec = makeSelfSpec({"--pebble-child", "--stdin-echo"});
    Spec.StandardInput = &*Stdin;
    Spec.StandardOutput = &*Stdout;

    auto Child = process::spawn(Spec);
    REQUIRE(Child);
    REQUIRE_FALSE(Stdin->isReadEndOpen()); // spawn 已关闭子进程端

    std::string const Message = "ping-data";
    auto Written = Stdin->write(std::span<std::byte const>(
        reinterpret_cast<std::byte const*>(Message.data()), Message.size()));
    REQUIRE(Written);
    REQUIRE(Written->Transferred == Message.size());
    Stdin->closeWriteEnd(); // EOF

    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);
    REQUIRE(drainPipe(*Stdout) == Message + "\n");
}

TEST_CASE("process: tryWait 运行中返回 nullopt") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--sleep", "30000"}));
    REQUIRE(Child);

    auto Pending = Child->tryWait();
    REQUIRE(Pending);
    REQUIRE_FALSE(*Pending); // 仍在运行

    REQUIRE(Child->terminate());
    auto Exit = Child->wait();
    REQUIRE(Exit);
#if defined(_WIN32)
    REQUIRE(Exit->State == EProcessState::Exited);
#else
    REQUIRE((Exit->State == EProcessState::Exited
             || Exit->State == EProcessState::Signaled));
#endif
}

TEST_CASE("process: terminate 终止子进程") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--sleep", "30000"}));
    REQUIRE(Child);
    REQUIRE(Child->isRunning());
    REQUIRE(Child->terminate());

    auto Exit = Child->wait();
    REQUIRE(Exit);
#if defined(_WIN32)
    REQUIRE(Exit->State == EProcessState::Exited);
#else
    REQUIRE((Exit->State == EProcessState::Exited
             || Exit->State == EProcessState::Signaled));
#endif
    REQUIRE_FALSE(Child->isRunning());
}

TEST_CASE("process: wait 超时") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--sleep", "30000"}));
    REQUIRE(Child);

    auto Exit = Child->wait(200);
    REQUIRE_FALSE(Exit); // 超时错误
    REQUIRE(Child->isRunning());

    REQUIRE(Child->kill());
    auto Final = Child->wait();
    REQUIRE(Final);
}

TEST_CASE("process: 管道非阻塞读返回 WouldBlock") {
    auto Pipe = pipe::make(true);
    REQUIRE(Pipe);
    std::array<std::byte, 16> Buffer{};
    auto Read = Pipe->read(Buffer);
    REQUIRE(Read);
    REQUIRE(Read->WouldBlock);
    REQUIRE(Read->Transferred == 0);
}

TEST_CASE("process: query 与 enumerate") {
    process_id const Self = pebble::infra::test::obtainSelfProcessId();
    auto SelfInfo = platform::queryProcessInfo(Self);
    REQUIRE(SelfInfo);
    REQUIRE(SelfInfo->Pid == Self);
    REQUIRE(SelfInfo->IsRunning);
    REQUIRE_FALSE(SelfInfo->Name.empty());
    REQUIRE(SelfInfo->ThreadCount > 0);

    auto All = platform::enumerateProcesses();
    REQUIRE(All);
    REQUIRE_FALSE(All->empty());
    bool FoundSelf = false;
    for (auto const& Info : *All) {
        if (Info.Pid == Self) {
            FoundSelf = true;
            break;
        }
    }
    REQUIRE(FoundSelf);
}

TEST_CASE("process: 元信息子进程数与存活探测") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--sleep", "30000"}));
    REQUIRE(Child);

    // 本进程此刻至少有一个直接子进程(正在睡眠的 Child)
    process_id const Self = pebble::infra::test::obtainSelfProcessId();
    auto SelfInfo = platform::queryProcessInfo(Self);
    REQUIRE(SelfInfo);
    REQUIRE(SelfInfo->ChildCount >= 1);

    // 子进程元信息: 父进程号正确且仍在运行
    auto ChildInfo = platform::queryProcessInfo(Child->pid());
    REQUIRE(ChildInfo);
    REQUIRE(ChildInfo->ParentPid == Self);
    REQUIRE(ChildInfo->IsRunning);
    REQUIRE(platform::isProcessRunning(Child->pid()));

    REQUIRE(Child->terminate());
    REQUIRE(Child->wait());
    REQUIRE_FALSE(platform::isProcessRunning(Child->pid()));
}

TEST_CASE("process: 元数据内嵌与进程树") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--sleep", "30000"}));
    REQUIRE(Child);

    // 元数据保存在 process 对象自身(树内结构, 零系统调用口径)
    process_id const Self = pebble::infra::test::obtainSelfProcessId();
    REQUIRE(Child->parentPid() == Self);
    REQUIRE(Child->childCount() == 0);
    REQUIRE(Child->startTime() > 0);
    REQUIRE(Child->threadCount() > 0);
    REQUIRE_FALSE(Child->name().empty());
    REQUIRE(Child->imagePath().find("test_process") != std::string_view::npos);
    REQUIRE_FALSE(Child->commandLine().empty());

    // 本进程根节点: 库启动时已定格, 元数据来自进程树
    auto SelfInfo = platform::queryProcessInfo(Self);
    REQUIRE(SelfInfo);
    REQUIRE(SelfInfo->IsRunning);
    REQUIRE(SelfInfo->ChildCount >= 1);          // 树内直接子进程数
    REQUIRE(SelfInfo->Name.find("test_process") != std::string::npos);
    REQUIRE_FALSE(SelfInfo->ImagePath.empty());

    // 树内子进程: 查询与对象内元数据一致
    auto ChildInfo = platform::queryProcessInfo(Child->pid());
    REQUIRE(ChildInfo);
    REQUIRE(ChildInfo->Pid == Child->pid());
    REQUIRE(ChildInfo->ParentPid == Self);
    REQUIRE(ChildInfo->IsRunning);
    REQUIRE(ChildInfo->ChildCount == 0);
    REQUIRE(ChildInfo->StartTime == Child->startTime());
    REQUIRE(ChildInfo->Name == Child->name());
    REQUIRE(ChildInfo->ImagePath == Child->imagePath());

    // 进程对象移动: 树节点地址稳定, 元数据与树内查询不受影响
    process Moved = std::move(*Child);
    REQUIRE(Moved.pid() != platform::InvalidProcessId);
    REQUIRE(Moved.parentPid() == Self);
    REQUIRE(Moved.name() == ChildInfo->Name);
    auto MovedInfo = platform::queryProcessInfo(Moved.pid());
    REQUIRE(MovedInfo);
    REQUIRE(MovedInfo->ParentPid == Self);

    // 退出后: 树内缓存状态同步为不运行(等待回收触发)
    REQUIRE(Moved.terminate());
    REQUIRE(Moved.wait());
    REQUIRE_FALSE(platform::isProcessRunning(Moved.pid()));
    auto DeadInfo = platform::queryProcessInfo(Moved.pid());
    REQUIRE(DeadInfo);
    REQUIRE_FALSE(DeadInfo->IsRunning);
}

TEST_CASE("process: 利用率采样(进程与整机)") {
    // 进程采样: 自旋线程产生可观测的 CPU 增量
    std::atomic<bool> Stop{false};
    std::thread Worker([&Stop] {
        while (!Stop.load(std::memory_order_relaxed)) {
        }
    });

    platform::process_sampler ProcSampler;
    process_id const Self = pebble::infra::test::obtainSelfProcessId();
    auto First = ProcSampler.sample(Self);
    REQUIRE(First);
    REQUIRE(First->ResidentBytes > 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    auto Second = ProcSampler.sample(Self);
    REQUIRE(Second);
    REQUIRE(Second->CpuPercent > 0.0);
    REQUIRE(Second->CpuTimeNs >= First->CpuTimeNs);

    Stop.store(true, std::memory_order_relaxed);
    Worker.join();

    // 整机采样: 两次采样之间系统 CPU 必有增量(含自旋线程)
    platform::system_sampler SystemSampler;
    auto SysFirst = SystemSampler.sample();
    REQUIRE(SysFirst);
    REQUIRE(SysFirst->TotalMemoryBytes > 0);
    REQUIRE(SysFirst->MemoryPercent > 0.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto SysSecond = SystemSampler.sample();
    REQUIRE(SysSecond);
    REQUIRE(SysSecond->CpuPercent > 0.0);
    REQUIRE(SysSecond->NetBytesReceived >= SysFirst->NetBytesReceived);
}

TEST_CASE("process: 子进程信息查询与父进程号") {
    auto Child = process::spawn(makeSelfSpec({"--pebble-child", "--sleep", "30000"}));
    REQUIRE(Child);

    auto Info = Child->query();
    REQUIRE(Info);
    REQUIRE(Info->IsRunning);
    REQUIRE(Info->ParentPid == pebble::infra::test::obtainSelfProcessId());
    REQUIRE_FALSE(Info->Name.empty());

    REQUIRE(platform::isProcessRunning(Child->pid()));
    REQUIRE(Child->terminate());
    REQUIRE(Child->wait());
    // 退出后不再运行(Windows 句柄仍持有退出码, POSIX 已回收)
    REQUIRE_FALSE(Child->isRunning());
}

TEST_CASE("process: 环境变量传递") {
    spawn_spec Spec = makeSelfSpec({"--pebble-child", "--env",
                                    "PEBBLE_TEST_ENV", "ok-value"});
    foundation::dynamic_array<std::pair<std::string, std::string>> Environment;
    Environment.append({"PEBBLE_TEST_ENV", "ok-value"});
    Spec.Environment = std::move(Environment);
    auto Child = process::spawn(Spec);
    REQUIRE(Child);
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0); // 子进程内校验失败会退出 2
}

TEST_CASE("process: 工作目录传递") {
    std::error_code ErrorCode;
    std::filesystem::path const Target = std::filesystem::temp_directory_path();
    auto Stdout = pipe::make();
    REQUIRE(Stdout);

    spawn_spec Spec = makeSelfSpec({"--pebble-child", "--cwd"});
    Spec.WorkingDirectory = Target.string();
    Spec.StandardOutput = &*Stdout;

    auto Child = process::spawn(Spec);
    REQUIRE(Child);
    auto Exit = Child->wait();
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);

    std::string Received = readLine(*Stdout);
    bool Equivalent = false;
    if (!Received.empty()) {
        Equivalent = std::filesystem::equivalent(
            std::filesystem::path(Received), Target, ErrorCode);
    }
    REQUIRE(Equivalent);
}

int main(int Argc, char** Argv) {
    if (Argc >= 2 && std::string_view(Argv[1]) == "--pebble-child") {
        return pebble::infra::test::runChildScenario(Argc, Argv);
    }
    return Catch::Session().run(Argc, Argv);
}

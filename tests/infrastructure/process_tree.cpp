// process_tree.cpp —— 进程树终止测试: 子进程 + 孙进程一并终止.

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <string>
#include <string_view>
#include <thread>

#include <infrastructure/platform/reality/process/process_info.hpp>
#include <infrastructure/platform/reality/process/process.hpp>
#include <tests/infrastructure/child_main.hpp>

namespace platform = pebble::infra::platform;
using platform::pipe;
using platform::process;
using platform::process_id;
using platform::spawn_spec;

namespace {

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

TEST_CASE("process: killTree 终止整棵进程树") {
    auto Stdout = pipe::make();
    REQUIRE(Stdout);

    spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = {"--pebble-child", "--grandchild"};
    Spec.NewProcessGroup = true; // POSIX 整组信号覆盖孙进程
    Spec.StandardOutput = &*Stdout;

    auto Child = process::spawn(Spec);
    REQUIRE(Child);

    // 子进程打印孙进程 pid 后进入长睡眠
    std::string const Line = readLine(*Stdout);
    REQUIRE(Line != "spawn-failed");
    REQUIRE_FALSE(Line.empty());
    process_id const GrandchildPid = static_cast<process_id>(std::stoull(Line));

    // 等待孙进程出现
    REQUIRE(pollUntil([&] { return platform::isProcessRunning(GrandchildPid); },
                      std::chrono::seconds(10)));
    if (!Child->isRunning()) {
        // 诊断: 子进程提前退出时报告退出码
        auto AlreadyExited = Child->tryWait();
        if (AlreadyExited && *AlreadyExited) {
            FAIL("child exited early: state="
                 + std::to_string(static_cast<i32>((*AlreadyExited)->State))
                 + " code=" + std::to_string((*AlreadyExited)->Code));
        }
    }
    REQUIRE(Child->isRunning());

    // 整树终止
    REQUIRE(Child->killTree());
    auto Exit = Child->wait();
    REQUIRE(Exit);

    // 孙进程必须一并退出
    REQUIRE(pollUntil(
        [&] { return !platform::isProcessRunning(GrandchildPid); },
        std::chrono::seconds(10)));
}

int main(int Argc, char** Argv) {
    if (Argc >= 2 && std::string_view(Argv[1]) == "--pebble-child") {
        return pebble::infra::test::runChildScenario(Argc, Argv);
    }
    return Catch::Session().run(Argc, Argv);
}

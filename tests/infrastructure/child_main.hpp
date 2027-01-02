// child_main.hpp —— 测试用子进程场景(三个测试可执行文件共用, 全部 inline).
//
// 约定: 测试可执行文件首参为 --pebble-child 时进入子进程模式, 第二参为
// 场景名, 其余为场景参数. 场景:
//   --echo <text>            打印一行到 stdout, 退出 0
//   --stderr <text>          打印一行到 stderr, 退出 0
//   --exit <code>            以 code 退出
//   --sleep <ms>             睡眠 ms 后退出 0
//   --env <key> <value>      校验环境变量 key == value(不等退出 2)
//   --cwd                    打印当前工作目录
//   --stdin-echo             读 stdin 至 EOF 后原样回写 stdout
//   --grandchild             spawn 自身 --sleep 30000, 打印孙进程 pid 后睡眠
//   --signal-wakeup <name>    打开命名唤醒原语并触发
//   --wait-wakeup <name> <ms> 等待命名唤醒原语, 打印 signaled/timeout
//   --shm-echo <path>        打开共享块并打印其文本内容
//   --channel-roundtrip <name> 连接命名通道, 收一帧并以 Type+1 回发

#pragma once

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <infrastructure/platform/reality/ipc/frame.hpp>
#include <infrastructure/platform/reality/ipc/ipc.hpp>
#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/platform/reality/ipc/shared_file_mapping.hpp>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <fcntl.h>
#  include <io.h>
#else
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#  endif
#endif

namespace pebble::infra::test {

using namespace pebble::infra::platform;

/**
 * @brief 本可执行文件完整路径.
 */
inline std::string obtainSelfExecutablePath() {
#if defined(_WIN32)
    wchar_t Buffer[MAX_PATH + 1]{};
    DWORD const Length = ::GetModuleFileNameW(nullptr, Buffer, MAX_PATH);
    if (Length == 0) {
        return {};
    }
    i32 const Utf8Length = ::WideCharToMultiByte(CP_UTF8, 0, Buffer,
        static_cast<i32>(Length), nullptr, 0, nullptr, nullptr);
    std::string Result(static_cast<size_t>(Utf8Length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, Buffer, static_cast<i32>(Length),
        Result.data(), Utf8Length, nullptr, nullptr);
    return Result;
#elif defined(__linux__)
    std::vector<char> Buffer(4096);
    ssize_t const Length = ::readlink("/proc/self/exe", Buffer.data(), Buffer.size() - 1);
    if (Length <= 0) {
        return {};
    }
    return std::string(Buffer.data(), static_cast<usize>(Length));
#elif defined(__APPLE__)
    u32 Size = 0;
    _NSGetExecutablePath(nullptr, &Size);
    std::vector<char> Buffer(Size);
    if (_NSGetExecutablePath(Buffer.data(), &Size) != 0) {
        return {};
    }
    return std::string(Buffer.data());
#endif
}

/**
 * @brief 本进程号.
 */
inline process_id obtainSelfProcessId() noexcept {
#if defined(_WIN32)
    return static_cast<process_id>(::GetCurrentProcessId());
#else
    return static_cast<process_id>(::getpid());
#endif
}

/**
 * @brief 读取当前工作目录(UTF-8).
 */
inline std::string obtainWorkingDirectory() {
#if defined(_WIN32)
    wchar_t Buffer[MAX_PATH + 1]{};
    DWORD const Length = ::GetCurrentDirectoryW(MAX_PATH, Buffer);
    if (Length == 0) {
        return {};
    }
    i32 const Utf8Length = ::WideCharToMultiByte(CP_UTF8, 0, Buffer,
        static_cast<i32>(Length), nullptr, 0, nullptr, nullptr);
    std::string Result(static_cast<size_t>(Utf8Length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, Buffer, static_cast<i32>(Length),
        Result.data(), Utf8Length, nullptr, nullptr);
    return Result;
#else
    char* const Cwd = ::getcwd(nullptr, 0);
    if (Cwd == nullptr) {
        return {};
    }
    std::string Result(Cwd);
    std::free(Cwd);
    return Result;
#endif
}

/**
 * @brief 子进程场景入口, 返回进程退出码.
 */
inline int runChildScenario(int Argc, char** Argv) {
    if (Argc < 3) {
        return 64;
    }
#if defined(_WIN32)
    // 标准流切二进制模式: 管道字节透明, 与 POSIX 行为一致(避免 \n→\r\n 翻译)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    // 输出无缓冲: 管道场景下 CRT 对 stdout 全缓冲, 不 flush 会让父进程
    // 等到子进程退出才读到输出
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::string_view const Action = Argv[2];

    if (Action == "--echo") {
        if (Argc < 4) {
            return 64;
        }
        std::println("{}", Argv[3]);
        return 0;
    }

    if (Action == "--stderr") {
        if (Argc < 4) {
            return 64;
        }
        std::fprintf(stderr, "%s\n", Argv[3]);
        return 0;
    }

    if (Action == "--exit") {
        if (Argc < 4) {
            return 64;
        }
        return std::atoi(Argv[3]);
    }

    if (Action == "--sleep") {
        if (Argc < 4) {
            return 64;
        }
        std::this_thread::sleep_for(
            std::chrono::milliseconds(std::atoll(Argv[3])));
        return 0;
    }

    if (Action == "--env") {
        if (Argc < 5) {
            return 64;
        }
        char const* Value = std::getenv(Argv[3]);
        if (Value == nullptr || std::string_view(Value) != Argv[4]) {
            return 2;
        }
        std::println("{}", Value);
        return 0;
    }

    if (Action == "--cwd") {
        std::string const Cwd = obtainWorkingDirectory();
        if (Cwd.empty()) {
            return 2;
        }
        std::println("{}", Cwd);
        return 0;
    }

    if (Action == "--stdin-echo") {
        std::string Received;
        char Buffer[256];
        for (;;) {
#if defined(_WIN32)
            DWORD Read = 0;
            if (!::ReadFile(::GetStdHandle(STD_INPUT_HANDLE), Buffer,
                            sizeof(Buffer), &Read, nullptr)
                || Read == 0) {
                break;
            }
#else
            ssize_t const Read = ::read(STDIN_FILENO, Buffer, sizeof(Buffer));
            if (Read <= 0) {
                break;
            }
#endif
            Received.append(Buffer, static_cast<size_t>(Read));
        }
        std::println("{}", Received);
        return 0;
    }

    if (Action == "--grandchild") {
        spawn_spec Spec;
        Spec.Executable = obtainSelfExecutablePath();
        Spec.Arguments = {"--pebble-child", "--sleep", "30000"};
        Spec.NewProcessGroup = false; // 继承本进程组, 保证 killTree 整树覆盖
        auto Grandchild = process::spawn(Spec);
        if (!Grandchild) {
            std::println("spawn-failed");
            return 2;
        }
        std::println("{}", Grandchild->pid());
        std::this_thread::sleep_for(std::chrono::seconds(30));
        return 0;
    }

    if (Action == "--signal-wakeup") {
        if (Argc < 4) {
            return 64;
        }
        auto NamedWakeup = wakeup::open(Argv[3]);
        if (!NamedWakeup || !NamedWakeup->signal()) {
            return 2;
        }
        return 0;
    }

    if (Action == "--wait-wakeup") {
        if (Argc < 5) {
            return 64;
        }
        auto NamedWakeup = wakeup::open(Argv[3]);
        if (!NamedWakeup) {
            return 3;
        }
        bool const Signaled = NamedWakeup->wait(
            static_cast<u64>(std::atoll(Argv[4])));
        std::println("{}", Signaled ? "signaled" : "timeout");
        return 0;
    }

    if (Action == "--shm-echo") {
        if (Argc < 4) {
            return 64;
        }
        auto Block = openSharedFileMapping(Argv[3], 64);
        if (!Block) {
            return 2;
        }
        std::string_view const Text(static_cast<char const*>(Block->Base), 64);
        std::println("{}", Text.substr(0, Text.find('\0')));
        return 0;
    }

    if (Action == "--channel-roundtrip") {
        if (Argc < 4) {
            return 64;
        }
        auto Channel = duplex_channel::connect(Argv[3]);
        if (!Channel) {
            return 2;
        }
        auto Received = platform::recvFrame(*Channel);
        if (!Received) {
            return 3;
        }
        auto Sent = platform::sendFrame(
            *Channel, Received->Type + 1,
            std::span<std::byte const>(Received->Payload.data(), Received->Payload.size()));
        if (!Sent) {
            return 4;
        }
        return 0;
    }

    return 64;
}

} // namespace pebble::infra::test

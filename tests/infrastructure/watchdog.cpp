// watchdog.cpp —— watchdog 工具模块测试(self-spawn 三级场景).
//
// 场景链路: 测试进程 → spawn 本可执行文件 --wd-engine(引擎模式)
//           引擎模式 → watchdog_session 拉起本可执行文件 --pebble-watchdog(watchdog 模式)
// 观察手段: watchdog 把事件写入收集器文件(START/LOST/日志行/END), 测试轮询断言.

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/watchdog/watchdog.hpp>
#include <infrastructure/platform/utilities/uid.hpp>
#include <tests/infrastructure/child_main.hpp>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#else
#  include <unistd.h>
#endif

namespace platform = pebble::infra::platform;
namespace watchdog = pebble::infra::watchdog;
using platform::process;
using platform::spawn_spec;

namespace {

std::string makeUnique(std::string_view Prefix) {
    return std::string(Prefix) + "-"
         + pebble::infra::uid::makeGUIdWithoutBackend().toString();
}

// ============================================================================
// watchdog 模式(子进程侧): 会话协议 --pebble-watchdog <块路径> 由工具前置附加,
// 用户静态参数跟随其后: --wd-watchdog <收集器路径> [--wd-suicide-gen1]
// ============================================================================
int runWatchdogScenario(int Argc, char** Argv) {
    std::string const CollectorPath = Argv[4];
    bool const SuicideGen1 = Argc >= 6
        && std::string_view(Argv[5]) == "--wd-suicide-gen1";

    auto Runtime = watchdog::watchdog_runtime::attach(Argv[2]);
    if (!Runtime) {
        std::ofstream Collector(CollectorPath, std::ios::app);
        Collector << "ATTACH-FAILED:" << Runtime.error().What << "\n" << std::flush;
        return 2;
    }

    std::ofstream Collector(CollectorPath, std::ios::app | std::ios::binary);
    Collector << "START:" << Runtime->generation() << "\n" << std::flush;

    if (SuicideGen1 && Runtime->generation() == 1) {
        // 模拟 watchdog 自身崩溃: 定时无收尾地终止整个进程
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(800));
#if defined(_WIN32)
            ::ExitProcess(3);
#else
            ::_exit(3);
#endif
        }).detach();
    }

    Runtime->OnEngineLost = [&Collector] {
        Collector << "LOST:1\n" << std::flush;
    };
    Runtime->OnLogLine = [&Collector](std::string_view Line) {
        Collector << Line << "\n" << std::flush;
        return true;
    };

    int const Code = Runtime->run();
    Collector << "END:" << Code << "\n" << std::flush;
    return Code;
}

// ============================================================================
// 引擎模式: --wd-engine <日志> <收集器> <崩溃拍> <总拍数> <自杀开关> <起始序号>
// ============================================================================
int runEngineScenario(int Argc, char** Argv) {
    std::string const LogPath = Argv[2];
    std::string const CollectorPath = Argv[3];
    i32 const CrashAfterBeat = std::stoi(Argv[4]);
    i32 const TotalBeats = std::stoi(Argv[5]);
    bool const SuicideGen1 = std::string_view(Argv[6]) == "1";
    i32 const StartIndex = std::stoi(Argv[7]);

    watchdog::watchdog_options Options;
    Options.LogPath = LogPath;
    Options.BeatIntervalMilliseconds = 200;
    Options.SampleIntervalMilliseconds = 300;
    Options.MissedBeatLimit = 3;
    Options.ChildSpec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Options.ChildSpec.Arguments = {"--wd-watchdog", CollectorPath};
    if (SuicideGen1) {
        Options.ChildSpec.Arguments.append("--wd-suicide-gen1");
    }

    auto Session = watchdog::watchdog_session::launch(Options);
    if (!Session) {
        std::println("launch-failed: {}", Session.error().What);
        return 2;
    }

    std::ofstream Log(LogPath, std::ios::app);
    for (i32 Beat = 1; Beat <= TotalBeats; ++Beat) {
        Log << "line-" << (StartIndex + Beat) << "\n";
        Log.flush();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        if (!Session->tick()) {
            break;
        }
        if (Beat == CrashAfterBeat) {
            Log.flush();
            // 模拟异常崩溃: 无任何收尾, 直接终止(OS 关闭管道写端)
#if defined(_WIN32)
            ::ExitProcess(77);
#else
            ::_exit(77);
#endif
        }
    }

    Session->requestShutdown();
    auto Exit = Session->waitForWatchdogExit(8000);
    return Exit && Exit->Code == 0 ? 0 : 3;
}

// ============================================================================
// 测试侧工具
// ============================================================================

std::string readFileAll(std::filesystem::path const& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    std::ostringstream Buffer;
    Buffer << Stream.rdbuf();
    return Buffer.str();
}

bool containsMarker(std::string const& Content, std::string_view Marker) {
    return Content.find(Marker) != std::string::npos;
}

/**
 * @brief 按行精确计数(避免 "line-1" 匹配到 "line-101"; 容忍 CRLF).
 */
i32 countExactLine(std::string const& Content, std::string_view Line) {
    i32 Count = 0;
    std::istringstream Lines(Content);
    std::string Current;
    while (std::getline(Lines, Current)) {
        if (!Current.empty() && Current.back() == '\r') {
            Current.pop_back();
        }
        if (Current == Line) {
            ++Count;
        }
    }
    return Count;
}

void waitForFileMarker(std::filesystem::path const& Path, std::string_view Marker,
                       std::chrono::milliseconds Timeout) {
    auto const Deadline = std::chrono::steady_clock::now() + Timeout;
    while (std::chrono::steady_clock::now() < Deadline) {
        if (std::filesystem::exists(Path)
            && containsMarker(readFileAll(Path), Marker)) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    FAIL("等待收集器标记超时: " + std::string(Marker));
}

/**
 * @brief 等待某行出现至少 MinCount 次(多轮运行共用收集器时用).
 */
void waitForFileLineCount(std::filesystem::path const& Path, std::string_view Line,
                          i32 MinCount, std::chrono::milliseconds Timeout) {
    auto const Deadline = std::chrono::steady_clock::now() + Timeout;
    while (std::chrono::steady_clock::now() < Deadline) {
        if (std::filesystem::exists(Path)
            && countExactLine(readFileAll(Path), Line) >= MinCount) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    FAIL("等待收集器行数超时: " + std::string(Line));
}

std::expected<process, platform::platform_error> spawnEngineChild(
    std::string const& LogPath, std::string const& CollectorPath,
    i32 CrashAfterBeat, i32 TotalBeats, bool SuicideGen1, i32 StartIndex) {
    spawn_spec Spec;
    Spec.Executable = pebble::infra::test::obtainSelfExecutablePath();
    Spec.Arguments = {
        "--wd-engine", LogPath, CollectorPath,
        std::to_string(CrashAfterBeat), std::to_string(TotalBeats),
        SuicideGen1 ? "1" : "0", std::to_string(StartIndex),
    };
    return process::spawn(Spec);
}

void removeSessionFiles(std::filesystem::path const& LogPath) {
    std::error_code ErrorCode;
    std::filesystem::remove(LogPath, ErrorCode);
    std::filesystem::remove(LogPath.string() + ".checkpoint", ErrorCode);
    std::filesystem::remove(LogPath.string() + ".checkpoint.tmp", ErrorCode);
    std::filesystem::remove(LogPath.string() + ".watchdog", ErrorCode);
}

} // namespace

// ============================================================================
// 用例
// ============================================================================

TEST_CASE("watchdog: 正常关停流程") {
    std::filesystem::path const LogPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-normal") + ".log");
    std::filesystem::path const CollectorPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-normal") + ".col");

    auto Engine = spawnEngineChild(LogPath.string(), CollectorPath.string(),
                                   /*CrashAfterBeat=*/0, /*TotalBeats=*/4,
                                   /*SuicideGen1=*/false, /*StartIndex=*/0);
    REQUIRE(Engine);
    auto Exit = Engine->wait(30000);
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 0);

    waitForFileMarker(CollectorPath, "END:0", std::chrono::seconds(20));
    std::string const Content = readFileAll(CollectorPath);
    REQUIRE(containsMarker(Content, "START:1"));
    REQUIRE_FALSE(containsMarker(Content, "LOST:"));   // 优雅关停不触发失联回调
    for (i32 I = 1; I <= 4; ++I) {
        REQUIRE(countExactLine(Content, "line-" + std::to_string(I)) == 1);
    }

    // 检查点 = 日志文件大小(全部处理完毕)
    std::ifstream Checkpoint(LogPath.string() + ".checkpoint");
    u64 Offset = 0;
    Checkpoint >> Offset;
    REQUIRE(Offset == std::filesystem::file_size(LogPath));

    removeSessionFiles(LogPath);
    std::filesystem::remove(CollectorPath);
}

TEST_CASE("watchdog: 引擎崩溃后 watchdog 善后") {
    std::filesystem::path const LogPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-crash") + ".log");
    std::filesystem::path const CollectorPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-crash") + ".col");

    auto Engine = spawnEngineChild(LogPath.string(), CollectorPath.string(),
                                   /*CrashAfterBeat=*/3, /*TotalBeats=*/3,
                                   /*SuicideGen1=*/false, /*StartIndex=*/0);
    REQUIRE(Engine);
    auto Exit = Engine->wait(30000);
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 77);   // 引擎硬退出

    waitForFileMarker(CollectorPath, "END:1", std::chrono::seconds(20));
    std::string const Content = readFileAll(CollectorPath);
    REQUIRE(containsMarker(Content, "LOST:1"));   // 异常路径: 先回调, 再处理
    for (i32 I = 1; I <= 3; ++I) {
        REQUIRE(countExactLine(Content, "line-" + std::to_string(I)) == 1);
    }

    removeSessionFiles(LogPath);
    std::filesystem::remove(CollectorPath);
}

TEST_CASE("watchdog: watchdog 早死自动重启并完成善后") {
    std::filesystem::path const LogPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-restart") + ".log");
    std::filesystem::path const CollectorPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-restart") + ".col");

    auto Engine = spawnEngineChild(LogPath.string(), CollectorPath.string(),
                                   /*CrashAfterBeat=*/14, /*TotalBeats=*/14,
                                   /*SuicideGen1=*/true, /*StartIndex=*/0);
    REQUIRE(Engine);
    auto Exit = Engine->wait(30000);
    REQUIRE(Exit);
    REQUIRE(Exit->Code == 77);

    waitForFileMarker(CollectorPath, "END:1", std::chrono::seconds(30));
    std::string const Content = readFileAll(CollectorPath);
    REQUIRE(containsMarker(Content, "START:1"));   // 第一代 watchdog 报过到
    REQUIRE(containsMarker(Content, "START:2"));   // 第二代被引擎自动拉起
    REQUIRE(containsMarker(Content, "LOST:1"));
    for (i32 I = 1; I <= 14; ++I) {
        REQUIRE(countExactLine(Content, "line-" + std::to_string(I)) == 1);
    }

    removeSessionFiles(LogPath);
    std::filesystem::remove(CollectorPath);
}

TEST_CASE("watchdog: 检查点跨引擎重启断点续传") {
    std::filesystem::path const LogPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-checkpoint") + ".log");
    std::filesystem::path const CollectorPath =
        std::filesystem::temp_directory_path() / (makeUnique("wd-checkpoint") + ".col");

    // 第一次运行: 引擎写 1-3 行后崩溃, watchdog 处理 1-3 行并落检查点
    {
        auto Engine = spawnEngineChild(LogPath.string(), CollectorPath.string(),
                                       /*CrashAfterBeat=*/3, /*TotalBeats=*/3,
                                       /*SuicideGen1=*/false, /*StartIndex=*/0);
        REQUIRE(Engine);
        auto Exit = Engine->wait(30000);
        REQUIRE(Exit);
        REQUIRE(Exit->Code == 77);
        waitForFileMarker(CollectorPath, "END:1", std::chrono::seconds(20));
    }

    // 第二次运行: 同一日志文件追加 101-103 行后崩溃;
    // 新 watchdog 从检查点续传, 只应处理增量, 不重复处理 1-3 行.
    // 注意: 等待 "END:1" 出现两次(第一次运行的旧标记会立即满足单次等待)
    {
        auto Engine = spawnEngineChild(LogPath.string(), CollectorPath.string(),
                                       /*CrashAfterBeat=*/3, /*TotalBeats=*/3,
                                       /*SuicideGen1=*/false, /*StartIndex=*/100);
        REQUIRE(Engine);
        auto Exit = Engine->wait(30000);
        REQUIRE(Exit);
        REQUIRE(Exit->Code == 77);
        waitForFileLineCount(CollectorPath, "END:1", 2, std::chrono::seconds(20));
    }

    std::string const Content = readFileAll(CollectorPath);
    for (i32 I = 1; I <= 3; ++I) {
        REQUIRE(countExactLine(Content, "line-" + std::to_string(I)) == 1);      // 仅第一次处理
        REQUIRE(countExactLine(Content, "line-" + std::to_string(I + 100)) == 1); // 第二次仅增量
    }
    REQUIRE(countExactLine(Content, "END:1") == 2);   // 两次善后各一次

    removeSessionFiles(LogPath);
    std::filesystem::remove(CollectorPath);
}

int main(int Argc, char** Argv) {
    if (Argc >= 2 && std::string_view(Argv[1]) == "--wd-engine") {
        return runEngineScenario(Argc, Argv);
    }
    if (watchdog::isWatchdogArgv(Argc, Argv)) {
        return runWatchdogScenario(Argc, Argv);
    }
    return Catch::Session().run(Argc, Argv);
}

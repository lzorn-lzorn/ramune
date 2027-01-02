// watchdog.cpp —— 引擎日志看门狗工具实现(平台无关; 少量 #ifdef 平台辅助).
//
// 心跳共享块布局(序列化进 <LogPath>.watchdog 文件, 双方编译同一份):
//   [watchdog_block][interprocess_mutex][...]
// 引擎侧持有: 块/互斥/唤醒/每代新 stdin 管道/子进程对象;
// watchdog 侧持有: 块视图/互斥/唤醒/日志与检查点路径.
//
// 存活判定(三源): 心跳序号停滞(疑似)→ stdin 管道 EOF(实锤: 引擎无论正常
// 退出还是崩溃, OS 都会关闭它持有的管道写端)→ 引擎 pid 复核(参考).

#include <infrastructure/watchdog/watchdog.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include <infrastructure/platform/os/ipc.hpp>
#include <infrastructure/platform/os/shared_file_mapping.hpp>
#include <infrastructure/platform/utilities/uid.hpp>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#else
#  include <unistd.h>
#  if defined(__linux__)
#    include <signal.h>
#    include <sys/prctl.h>
#  endif
#endif

namespace pebble::infra::watchdog {

// 本文件组合大量 platform 层原语, 文件级引入(仅本 TU 生效, 不进头文件)
using namespace pebble::infra::platform;

namespace {

constexpr u32 WatchdogBlockMagic = 0x57444742u;   // "WDGB"
constexpr usize MaxLogPathLength = 1024;
constexpr usize MaxWakeupNameLength = 128;

/**
 * @brief 心跳共享块头部(驻留共享内存, 双方同布局).
 */
struct watchdog_block {
    u32 MagicValue{0};
    u32 Generation{1};
    u64 EnginePid{0};
    u64 WatchdogPid{0};
    u64 EngineSequence{0};
    u64 WatchdogSequence{0};
    u64 ShutdownFlag{0};
    u64 BeatIntervalMs{500};
    u64 SampleIntervalMs{1000};
    u64 MissedBeatLimit{3};
    char LogPath[MaxLogPathLength]{};
    char WakeupName[MaxWakeupNameLength]{};
};

constexpr usize WatchdogBlockSize = sizeof(watchdog_block) + 256;
constexpr usize WatchdogMutexOffset = (sizeof(watchdog_block) + 7) & ~usize{7};

std::string makeWakeupName() {
    return "pebble.watchdog."
         + pebble::infra::uid::makeGUIdWithoutBackend().toString();
}

process_id obtainSelfProcessId() noexcept {
#if defined(_WIN32)
    return static_cast<process_id>(::GetCurrentProcessId());
#else
    return static_cast<process_id>(::getpid());
#endif
}

i64 nowMilliseconds() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/**
 * @brief watchdog 侧非阻塞读 stdin(引擎持有的写端全关 → EOF = 引擎已退出).
 * @return 1=有数据; 0=无数据; -1=EOF
 */
int readStdinNonBlocking(std::byte* Buffer, usize Capacity) {
#if defined(_WIN32)
    HANDLE const Handle = ::GetStdHandle(STD_INPUT_HANDLE);
    DWORD Available = 0;
    if (!::PeekNamedPipe(Handle, nullptr, 0, nullptr, &Available, nullptr)) {
        return ::GetLastError() == ERROR_BROKEN_PIPE ? -1 : 0;
    }
    if (Available == 0) {
        return 0;
    }
    DWORD Read = 0;
    if (!::ReadFile(Handle, Buffer, static_cast<DWORD>(Capacity), &Read, nullptr)) {
        return 0;
    }
    return Read > 0 ? 1 : -1;
#else
    for (;;) {
        ssize_t const Read = ::read(STDIN_FILENO, Buffer, Capacity);
        if (Read > 0) {
            return 1;
        }
        if (Read == 0) {
            return -1;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return 0;
    }
#endif
}

/**
 * @brief 原子写检查点: 临时文件 + rename(POSIX rename 原子; 其余平台尽力).
 */
void writeCheckpoint(std::string const& CheckpointPath, u64 Offset) {
    std::ofstream Temp(CheckpointPath + ".tmp", std::ios::trunc);
    if (!Temp) {
        return;
    }
    Temp << Offset << "\n";
    Temp.close();
    std::error_code ErrorCode;
    std::filesystem::remove(CheckpointPath, ErrorCode);
    std::filesystem::rename(CheckpointPath + ".tmp", CheckpointPath, ErrorCode);
}

/**
 * @brief 读检查点; 日志被截断/轮转时重置为 0(从头处理).
 */
u64 readCheckpoint(std::string const& CheckpointPath, u64 LogSize) {
    std::ifstream Stream(CheckpointPath);
    u64 Offset = 0;
    Stream >> Offset;
    return Offset <= LogSize ? Offset : 0;
}

} // namespace

// ============================================================================
// watchdog_session(引擎侧)
// ============================================================================

class watchdog_session::session_impl {
public:
    watchdog_options Options;
    std::string BlockPath;
    std::string WakeupName;
    shared_file_mapping Block;
    interprocess_mutex Mutex;
    wakeup Notify;
    pipe StdinPipe;
    process WatchdogProcess;
    u32 Generation{1};
    u32 Restarts{0};
    u64 LastWatchdogSequence{0};
    u64 MissedWatchdogBeats{0};
    i64 LastBeatTimeMs{0};
    i64 NextRestartTimeMs{0};
    i64 StallGraceUntilMs{0};   // 新 watchdog 的启动宽限: 此时间前不做停滞判定
    bool ShutdownRequested{false};
    bool Failed{false};
    bool HasChild{false};

    ~session_impl() {
        // 正常关停路径由引擎析构清理衬底文件; 崩溃路径残留的文件下次 launch 复用
        closeSharedFileMapping(Block);
        std::error_code ErrorCode;
        std::filesystem::remove(BlockPath, ErrorCode);
    }

    watchdog_block* control() noexcept {
        return static_cast<watchdog_block*>(Block.Base);
    }

    /**
     * @brief 拉起新一代 watchdog(每代新管道; 会话协议参数前置).
     */
    std::expected<process, platform_error> doSpawnWatchdog() {
        auto Stdin = pipe::make(/*NonBlockingRead=*/true);
        if (!Stdin) {
            return std::unexpected(std::move(Stdin.error()));
        }
        spawn_spec Spec = Options.ChildSpec;
        foundation::dynamic_array<std::string> Arguments;
        Arguments.reserve(Spec.Arguments.size() + 2);
        Arguments.append(std::string(WatchdogArgvFlag));
        Arguments.append(BlockPath);
        Arguments.append(Spec.Arguments.begin(), Spec.Arguments.end());
        Spec.Arguments = std::move(Arguments);
        Spec.StandardInput = &*Stdin;   // 工具接管, 覆盖用户设置

        auto Child = process::spawn(Spec);
        if (!Child) {
            return std::unexpected(std::move(Child.error()));
        }
        StdinPipe = std::move(*Stdin);
        return Child;
    }
};

watchdog_session::watchdog_session() noexcept = default;
watchdog_session::~watchdog_session() = default;
watchdog_session::watchdog_session(watchdog_session&& Other) noexcept = default;
watchdog_session& watchdog_session::operator=(watchdog_session&& Other) noexcept = default;

std::expected<watchdog_session, platform_error> watchdog_session::launch(
    watchdog_options const& Options) {
    if (Options.LogPath.empty()) {
        return std::unexpected(platform_error{EINVAL, "日志路径为空"});
    }
    if (Options.ChildSpec.Executable.empty()) {
        return std::unexpected(platform_error{EINVAL, "子进程可执行文件为空"});
    }

    auto State = std::make_unique<session_impl>();
    State->Options = Options;
    State->BlockPath = Options.LogPath + ".watchdog";
    State->WakeupName = makeWakeupName();

    auto Block = createSharedFileMapping(State->BlockPath, WatchdogBlockSize);
    if (!Block) {
        return std::unexpected(std::move(Block.error()));
    }
    State->Block = std::move(*Block);

    auto Mutex = interprocess_mutex::makeInBlock(State->Block, WatchdogMutexOffset);
    if (!Mutex) {
        return std::unexpected(std::move(Mutex.error()));
    }
    State->Mutex = std::move(*Mutex);

    auto Notify = wakeup::create(State->WakeupName);
    if (!Notify) {
        return std::unexpected(std::move(Notify.error()));
    }
    State->Notify = std::move(*Notify);

    // 写块头: 魔数握手 + 代数/pid + 间隔参数 + 会合信息(会话自包含)
    watchdog_block* const Control = State->control();
    *Control = watchdog_block{};
    Control->MagicValue = WatchdogBlockMagic;
    Control->Generation = 1;
    Control->EnginePid = obtainSelfProcessId();
    Control->BeatIntervalMs = Options.BeatIntervalMilliseconds;
    Control->SampleIntervalMs = Options.SampleIntervalMilliseconds;
    Control->MissedBeatLimit = Options.MissedBeatLimit;
    std::strncpy(Control->LogPath, Options.LogPath.c_str(), MaxLogPathLength - 1);
    std::strncpy(Control->WakeupName, State->WakeupName.c_str(), MaxWakeupNameLength - 1);

    auto Spawned = State->doSpawnWatchdog();
    if (!Spawned) {
        return std::unexpected(std::move(Spawned.error()));
    }
    State->WatchdogProcess = std::move(*Spawned);
    State->HasChild = true;
    State->LastBeatTimeMs = nowMilliseconds();
    // 启动宽限: 子进程需要时间完成 attach 并写出第一拍回执
    State->StallGraceUntilMs = nowMilliseconds() + 1000;

    watchdog_session Result;
    Result.SessionState = std::move(State);
    return Result;
}

bool watchdog_session::tick() {
    if (!SessionState) {
        return false;
    }
    auto& State = *SessionState;
    if (State.Failed) {
        return false;
    }

    // 关停等待: 不再重启, 直到 watchdog 退出
    if (State.ShutdownRequested) {
        if (!State.HasChild || !State.WatchdogProcess.isRunning()) {
            if (State.HasChild) {
                (void)State.WatchdogProcess.tryWait();   // reap
            }
            State.Failed = true;
            return false;
        }
        return true;
    }

    i64 const Now = nowMilliseconds();

    // 心跳节拍
    if (Now - State.LastBeatTimeMs >= static_cast<i64>(State.Options.BeatIntervalMilliseconds)) {
        State.Mutex.lock();
        State.control()->EngineSequence += 1;
        State.Mutex.unlock();
        State.Notify.signal();
        State.LastBeatTimeMs = Now;
    }

    // 监督: 进程退出或回执停滞
    u64 WatchdogSequence = 0;
    State.Mutex.lock();
    WatchdogSequence = State.control()->WatchdogSequence;
    State.Mutex.unlock();

    bool const ProcessGone = State.HasChild && !State.WatchdogProcess.isRunning();
    if (Now >= State.StallGraceUntilMs
        && WatchdogSequence == State.LastWatchdogSequence) {
        ++State.MissedWatchdogBeats;
    } else {
        State.MissedWatchdogBeats = 0;
        State.LastWatchdogSequence = WatchdogSequence;
    }
    bool const HeartbeatGone = State.MissedWatchdogBeats >= State.Options.MissedBeatLimit;

    // 死亡处理仅在"仍持有子进程"时执行一次: 之后 HasChild=false,
    // 后续 tick 直接走"到点重启"分支, 避免反复重置退避计时/累加重启数
    if (State.HasChild && (ProcessGone || HeartbeatGone)) {
        if (ProcessGone) {
            (void)State.WatchdogProcess.tryWait();   // reap
        } else {
            State.WatchdogProcess.terminate(true);
            (void)State.WatchdogProcess.wait(3000);
        }
        State.HasChild = false;
        State.MissedWatchdogBeats = 0;
        State.LastWatchdogSequence = 0;

        if (State.Restarts >= State.Options.MaxRestarts) {
            State.Failed = true;
            if (State.Options.OnWatchdogDead) {
                State.Options.OnWatchdogDead(
                    platform_error{0, "watchdog 重启次数耗尽"});
            }
            return false;
        }
        // 指数退避(不阻塞 tick, 到点再重启)
        u64 const BackoffMs = std::min<u64>(
            5000, 100u << std::min<u32>(State.Restarts, 5u));
        State.NextRestartTimeMs = Now + static_cast<i64>(BackoffMs);
        ++State.Restarts;
    }

    // 到点重启: 代数 +1, 新 watchdog 凭代数确认自己是当前代
    if (!State.HasChild && !State.ShutdownRequested && Now >= State.NextRestartTimeMs) {
        ++State.Generation;
        State.Mutex.lock();
        State.control()->Generation = State.Generation;
        State.control()->WatchdogSequence = 0;
        State.Mutex.unlock();

        auto Spawned = State.doSpawnWatchdog();
        if (!Spawned) {
            State.Failed = true;
            if (State.Options.OnWatchdogDead) {
                State.Options.OnWatchdogDead(Spawned.error());
            }
            return false;
        }
        State.WatchdogProcess = std::move(*Spawned);
        State.HasChild = true;
        // 新 watchdog 的启动宽限 + 停滞计数清零
        State.StallGraceUntilMs = nowMilliseconds() + 1000;
        State.MissedWatchdogBeats = 0;
        State.LastWatchdogSequence = 0;
        if (State.Options.OnWatchdogRestarted) {
            State.Options.OnWatchdogRestarted(State.Generation);
        }
    }
    return true;
}

void watchdog_session::requestShutdown() noexcept {
    if (!SessionState) {
        return;
    }
    auto& State = *SessionState;
    State.Mutex.lock();
    State.control()->ShutdownFlag = 1;
    State.Mutex.unlock();
    State.Notify.signal();
    State.StdinPipe.closeWriteEnd();   // EOF: 实锤信号, 同时唤醒阻塞中的 watchdog
    State.ShutdownRequested = true;
}

std::expected<exit_status, platform_error> watchdog_session::waitForWatchdogExit(
    u64 TimeoutMilliseconds) {
    if (!SessionState) {
        return std::unexpected(platform_error{EINVAL, "会话未创建"});
    }
    return SessionState->WatchdogProcess.wait(TimeoutMilliseconds);
}

process_id watchdog_session::watchdogPid() const noexcept {
    return SessionState && SessionState->HasChild
        ? SessionState->WatchdogProcess.pid() : InvalidProcessId;
}

u32 watchdog_session::generation() const noexcept {
    return SessionState ? SessionState->Generation : 0;
}

bool watchdog_session::isWatchdogAlive() const noexcept {
    return SessionState && SessionState->HasChild
        && SessionState->WatchdogProcess.isRunning();
}

// ============================================================================
// watchdog_runtime(watchdog 侧)
// ============================================================================

class watchdog_runtime::runtime_impl {
public:
    shared_file_mapping Block;
    interprocess_mutex Mutex;
    wakeup Notify;
    std::string LogPath;
    std::string CheckpointPath;
    u64 EnginePid{0};
    u32 Generation{1};
    u64 SampleIntervalMs{1000};
    u64 MissedBeatLimit{3};
    u64 LastSeenSequence{0};
    u64 Misses{0};

    watchdog_block* control() noexcept {
        return static_cast<watchdog_block*>(Block.Base);
    }
};

watchdog_runtime::watchdog_runtime() noexcept = default;
watchdog_runtime::~watchdog_runtime() = default;
watchdog_runtime::watchdog_runtime(watchdog_runtime&& Other) noexcept = default;
watchdog_runtime& watchdog_runtime::operator=(watchdog_runtime&& Other) noexcept = default;

std::expected<watchdog_runtime, platform_error> watchdog_runtime::attach(
    std::string_view BlockPath) {
    auto Block = openSharedFileMapping(std::string(BlockPath), WatchdogBlockSize);
    if (!Block) {
        return std::unexpected(std::move(Block.error()));
    }
    watchdog_block* const Control = static_cast<watchdog_block*>(Block->Base);
    if (Control->MagicValue != WatchdogBlockMagic) {
        return std::unexpected(platform_error{0, "心跳块魔数不匹配(新旧版本共存?)"});
    }

    auto State = std::make_unique<runtime_impl>();
    State->Block = std::move(*Block);   // 映射基址不变, Control 依然有效
    State->LogPath = Control->LogPath;
    State->EnginePid = Control->EnginePid;
    State->Generation = Control->Generation;
    State->SampleIntervalMs = Control->SampleIntervalMs;
    State->MissedBeatLimit = Control->MissedBeatLimit;
    State->CheckpointPath = State->LogPath + ".checkpoint";
    State->LastSeenSequence = Control->EngineSequence;

    auto Mutex = interprocess_mutex::openOrCreateInBlock(State->Block, WatchdogMutexOffset);
    if (!Mutex) {
        return std::unexpected(std::move(Mutex.error()));
    }
    State->Mutex = std::move(*Mutex);

    // create 幂等: 引擎仍存活时复用其创建的原语; 引擎已崩溃(原语随其销毁,
    // Win32 命名对象)时自行重建 —— 保证"重启竞态"下 attach 依然成功
    auto Notify = wakeup::create(Control->WakeupName);
    if (!Notify) {
        return std::unexpected(std::move(Notify.error()));
    }
    State->Notify = std::move(*Notify);

    // 内核级保底: Linux 引擎死亡直接收 SIGTERM(不依赖任何 IPC 正确性).
    // 不在此硬性校验 getppid: 引擎可能在 spawn 之后瞬间崩溃(重启竞态),
    // 该情形交给 run() 的首轮 EOF 判定处理.
#if defined(__linux__)
    ::prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif

    // 报到: 填写自己的 pid, 供引擎侧查询
    State->Mutex.lock();
    State->control()->WatchdogPid = obtainSelfProcessId();
    State->Mutex.unlock();

    watchdog_runtime Result;
    Result.RuntimeState = std::move(State);
    return Result;
}

int watchdog_runtime::run() {
    if (!RuntimeState) {
        return 2;
    }
    auto& State = *RuntimeState;

    auto DoCleanup = [&](bool Graceful) -> int {
        if (!Graceful && OnEngineLost) {
            OnEngineLost();   // 失联回调: 用户先做自己的事(快照/告警)
        }
        // 日志当前大小 + 检查点 → 只处理增量
        std::ifstream Probe(State.LogPath, std::ios::binary | std::ios::ate);
        u64 const LogSize = Probe ? static_cast<u64>(Probe.tellg()) : 0;
        u64 const Offset = readCheckpoint(State.CheckpointPath, LogSize);

        std::ifstream Log(State.LogPath, std::ios::binary);
        if (Log) {
            Log.seekg(static_cast<std::streamoff>(Offset));
        }
        std::string Line;
        while (Log && std::getline(Log, Line)) {
            // 日志可能是 CRLF(引擎文本模式写入): 剥掉行尾 \r, 回调收到干净行
            if (!Line.empty() && Line.back() == '\r') {
                Line.pop_back();
            }
            if (OnLogLine && !OnLogLine(Line)) {
                return Graceful ? 0 : 1;   // 用户中止: 检查点不推进, 下次重试
            }
        }
        writeCheckpoint(State.CheckpointPath, LogSize);
        return Graceful ? 0 : 1;
    };

    std::array<std::byte, 256> Buffer{};
    for (;;) {
        State.Notify.wait(State.SampleIntervalMs);   // 采样节拍(兼唤醒)

        u64 EngineSequence = 0;
        u64 Shutdown = 0;
        u32 Generation = 0;
        State.Mutex.lock();
        EngineSequence = State.control()->EngineSequence;
        Shutdown = State.control()->ShutdownFlag;
        Generation = State.control()->Generation;
        State.Mutex.unlock();

        if (Generation != State.Generation) {
            return 0;   // 已被新一代 watchdog 顶替, 让位退出
        }

        if (EngineSequence == State.LastSeenSequence) {
            ++State.Misses;
        } else {
            State.Misses = 0;
            State.LastSeenSequence = EngineSequence;
        }

        int const StdinState = readStdinNonBlocking(Buffer.data(), Buffer.size());
        bool const EngineEof = StdinState < 0;

        if (Shutdown) {
            return DoCleanup(true);   // 引擎主动关停: 处理剩余日志后退出
        }
        if (EngineEof || State.Misses >= State.MissedBeatLimit) {
            // 竞态防护: EOF 可见意味着引擎的"写标志→关管道"序列已完成,
            // 此处复核标志可区分"刚发起的优雅关停"与真正的崩溃
            // (标志写入发生在关管道之前, 互斥量的 release/acquire 保证可见)
            u64 ShutdownRecheck = 0;
            State.Mutex.lock();
            ShutdownRecheck = State.control()->ShutdownFlag;
            State.Mutex.unlock();
            if (ShutdownRecheck) {
                return DoCleanup(true);
            }
            // 疑似死亡 → 父 pid 复核(注意 POSIX 僵尸短窗口 kill(pid,0) 仍为真,
            // EOF 才是实锤)
            bool const ParentGone = EngineEof || !isProcessRunning(State.EnginePid);
            if (ParentGone) {
                return DoCleanup(false);   // 异常死亡: 善后 → 然后 watchdog 才死
            }
        }

        State.Mutex.lock();
        State.control()->WatchdogSequence += 1;   // 回执: 引擎确认 watchdog 存活
        State.Mutex.unlock();
    }
}

u32 watchdog_runtime::generation() const noexcept {
    return RuntimeState ? RuntimeState->Generation : 0;
}

} // namespace pebble::infra::watchdog

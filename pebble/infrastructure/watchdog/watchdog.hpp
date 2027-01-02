// watchdog.hpp —— 引擎日志看门狗工具(平台无关, 建立在 platform 原语之上).
//
// 定位: 组合 platform 层的 process / pipe / shared_file_mapping /
// interprocess_mutex / wakeup 而成的看门狗会话, 不新增平台代码. 场景:
//   * 引擎写日志 → watchdog 监视引擎存活 → 引擎异常死亡 → watchdog 先执行
//     善后(逐行回调处理"检查点以来的日志", 如上传/归档/告警) → 然后退出
//     (标准 watchdog 生命周期: 失联 → 回调 → 操作 → 死);
//   * 引擎侧反向监督: watchdog 先死 → 自动重启(代数 +1, 指数退避),
//     新 watchdog 凭检查点断点续传, 之前的操作进度不丢;
//   * 不考虑双方同时异常退出.
//
// 会话协议(自包含): 引擎 spawn 时只附加 {"--pebble-watchdog", <块路径>} 两个
// 前置参数, 日志路径/唤醒名/各间隔参数全部序列化进心跳共享块, 子进程
// attach 块路径即可获得全部会话配置; 用户的静态参数跟随在协议参数之后.
//
// 文件布局(由工具派生, 用户只提供 LogPath):
//   <LogPath>              引擎日志(引擎写, watchdog 只读)
//   <LogPath>.watchdog     心跳共享块衬底文件(正常关停时由会话析构清理)
//   <LogPath>.checkpoint   watchdog 处理进度(字节偏移; 跨 watchdog 重启续传)
//
// 已知边界:
//   * 引擎崩溃时会话析构不执行, 心跳块衬底文件会残留, 下次 launch 复用
//     (OPEN_ALWAYS 语义), 无害;
//   * POSIX 命名信号量(wakeup 衬底)在创建方崩溃时会遗留, 属已知小泄漏,
//     重启后不再被引用;
//   * 析构不终止 watchdog: 引擎崩溃场景依赖 OS 关句柄让 watchdog 自行善后.

#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <foundation/type.hpp>
#include <infrastructure/platform/os/common.hpp>
#include <infrastructure/platform/os/process.hpp>

namespace pebble::infra::watchdog {

/**
 * @brief 引擎侧配置.
 */
struct watchdog_options {
    std::string LogPath;     ///< 引擎日志路径(心跳块/检查点路径由此派生)
    platform::spawn_spec ChildSpec;  ///< 子进程参数; 会话协议参数由工具前置附加,
                             ///< StandardInput 由工具接管, 用户不要设置
    u64 BeatIntervalMilliseconds{500};     ///< 引擎心跳间隔
    u64 SampleIntervalMilliseconds{1000};  ///< watchdog 采样间隔
    u64 MissedBeatLimit{3};                ///< 失联判定拍数
    u32 MaxRestarts{5};                    ///< watchdog 重启上限
    std::function<void(u32 Generation)> OnWatchdogRestarted;  ///< 每次重启后回调
    std::function<void(platform::platform_error)> OnWatchdogDead;  ///< 重启耗尽(最终失败)
};

/**
 * @brief 引擎侧: 拉起并监督 watchdog(无内部线程, 由引擎主循环驱动).
 */
class watchdog_session {
public:
    watchdog_session() noexcept;
    ~watchdog_session();
    watchdog_session(watchdog_session&& Other) noexcept;
    watchdog_session& operator=(watchdog_session&& Other) noexcept;
    watchdog_session(watchdog_session const&) = delete;
    watchdog_session& operator=(watchdog_session const&) = delete;

    /**
     * @brief 创建共享块/互斥/唤醒并拉起首代 watchdog.
     * @param Options 会话配置
     * @return 有效会话; 失败返回 platform_error
     */
    static std::expected<watchdog_session, platform::platform_error> launch(
        watchdog_options const& Options);

    /**
     * @brief 每帧调用: 内部按节拍写心跳/唤醒, 监督 watchdog 存活,
     *        死亡则按退避重启(代数 +1), 重启耗尽回调 OnWatchdogDead.
     *        调用频率不限, 未到节拍自动跳过; 本函数不退避阻塞.
     * @return false 表示 watchdog 已最终死亡(OnWatchdogDead 已回调),
     *         或优雅关停已完成
     */
    bool tick();

    /**
     * @brief 请求优雅关停: 置关停标志 + 唤醒 + 关管道写端;
     *        watchdog 处理完剩余日志后退出, 不立即完成.
     */
    void requestShutdown() noexcept;

    /**
     * @brief 阻塞等待 watchdog 退出并回收.
     * @param TimeoutMilliseconds 0 表示无限等待
     */
    std::expected<platform::exit_status, platform::platform_error>
    waitForWatchdogExit(
        u64 TimeoutMilliseconds = platform::InfiniteTimeoutMilliseconds);

    [[nodiscard]] platform::process_id watchdogPid() const noexcept;
    [[nodiscard]] u32 generation() const noexcept;
    [[nodiscard]] bool isWatchdogAlive() const noexcept;

private:
    class session_impl;
    std::unique_ptr<session_impl> SessionState;
};

/**
 * @brief 子进程侧: watchdog 运行时.
 */
class watchdog_runtime {
public:
    watchdog_runtime() noexcept;
    ~watchdog_runtime();
    watchdog_runtime(watchdog_runtime&& Other) noexcept;
    watchdog_runtime& operator=(watchdog_runtime&& Other) noexcept;
    watchdog_runtime(watchdog_runtime const&) = delete;
    watchdog_runtime& operator=(watchdog_runtime const&) = delete;

    /**
     * @brief 从心跳块路径附着会话(日志路径/唤醒名/间隔参数都从块内读).
     */
    static std::expected<watchdog_runtime, platform::platform_error> attach(
        std::string_view BlockPath);

    /**
     * @brief 运行至会话结束(阻塞):
     *        引擎正常关停 → 处理剩余日志 → 返回 0;
     *        引擎异常死亡 → OnEngineLost → 逐行喂 OnLogLine → 落检查点
     *        → 返回 1(然后 watchdog 退出);
     *        被新一代 watchdog 顶替 → 返回 0.
     */
    int run();

    /**
     * @brief 善后回调: 检查点以来的每行日志喂给调用方(如上传).
     * @return false 中止善后且不推进检查点(下次 watchdog 重试);
     *         未设置则视为已处理(照常推进检查点)
     */
    std::function<bool(std::string_view Line)> OnLogLine;

    /**
     * @brief 可选: 判定引擎异常死亡后、开始处理日志前调用.
     */
    std::function<void()> OnEngineLost;

    [[nodiscard]] u32 generation() const noexcept;

private:
    class runtime_impl;
    std::unique_ptr<runtime_impl> RuntimeState;
};

/// 会话协议标志(argv[1]).
inline constexpr std::string_view WatchdogArgvFlag = "--pebble-watchdog";

/**
 * @brief 子进程 main 分发判定: argv[1] 是否为会话协议标志.
 */
inline bool isWatchdogArgv(i32 Argc, char** Argv) noexcept {
    return Argc >= 3 && std::string_view(Argv[1]) == WatchdogArgvFlag;
}

} // namespace pebble::infra::watchdog

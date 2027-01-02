// process.hpp —— 跨平台进程管理公共接口.
//
// 定位: 进程生命周期(创建/终止/等待/进程树终止)与进程信息查询的统一封装.
// Windows 后端基于 CreateProcessW/Toolhelp32, POSIX 后端基于 posix_spawn/
// waitpid//proc(或 sysctl/libproc). 所有可能失败的 API 返回
// std::expected<..., platform_error>, 绝不抛异常.
//
// 语义约定:
//   * spawn 成功后, 传入管道的"子进程端"由 spawn 负责在父进程侧关闭
//     (StandardInput 的读端、StandardOutput/StandardError 的写端),
//     调用方持有互补端继续读写;
//   * wait/tryWait 仅对"本对象创建的子进程"有效(POSIX 语义), 任意进程的
//     存活探测用 isProcessRunning/queryProcessInfo;
//   * 析构不自动 kill 也不自动 wait: 不回收的子进程在 POSIX 上会滞留为
//     僵尸, 需要回收语义时显式调用 wait/tryWait, 或按 Detached 创建.

#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/os/common.hpp>

namespace pebble::infra::platform {

using process_id = u64;

/// 无效进程号(默认构造的 process 对象).
inline constexpr process_id InvalidProcessId = 0;

/**
 * @brief 进程粗粒度状态.
 */
enum class EProcessState {
    Unknown,   ///< 状态未知
    Running,   ///< 仍在运行
    Exited,    ///< 正常退出(Code 为退出码)
    Signaled,  ///< 被信号终止(Code 为信号编号, 仅 POSIX)
    Stopped,   ///< 已停止(保留, 当前后端不上报)
    Zombie     ///< 已退出但尚未被父进程回收(仅 POSIX)
};

/**
 * @brief 进程退出结果.
 * @note Windows 无信号概念, State 只会是 Exited; POSIX 上被信号终止时
 *       为 Signaled, Code 为信号编号.
 */
struct exit_status {
    EProcessState State{EProcessState::Unknown};
    i32 Code{0};
};

/**
 * @brief 进程信息快照.
 * @note StartTime 为平台时钟刻度(Windows: 100ns 自 1601; Linux: 时钟
 *       tick; macOS: Unix 秒), 仅用于同平台下校验进程身份, 不可跨平台比较.
 */
struct process_info {
    process_id Pid{InvalidProcessId};
    process_id ParentPid{InvalidProcessId};
    std::string Name;        ///< 可执行文件名
    std::string ImagePath;   ///< 完整路径
    std::string CommandLine; ///< 完整命令行(平台不支持或权限不足时为空)
    bool IsRunning{false};
    bool IsZombie{false};
    f64 CpuSeconds{0.0};    ///< 用户态+内核态累计 CPU 时间
    u64 StartTime{0};
    usize ResidentBytes{0}; ///< 常驻内存字节数
    u32 ThreadCount{0};
};

class pipe;

/**
 * @brief 进程创建规格.
 */
struct spawn_spec {
    std::string Executable; ///< 可执行文件路径(UTF-8)
    foundation::dynamic_array<std::string> Arguments; ///< 参数(不含 argv[0])
    /// nullopt = 继承父进程环境.
    std::optional<foundation::dynamic_array<std::pair<std::string, std::string>>> Environment;
    std::optional<std::string> WorkingDirectory; ///< nullopt = 继承父工作目录
    pipe* StandardInput{nullptr};  ///< 子进程标准输入(父写子读)
    pipe* StandardOutput{nullptr}; ///< 子进程标准输出(子写父读)
    pipe* StandardError{nullptr};  ///< 子进程标准错误(子写父读)
    bool Detached{false};          ///< POSIX: 新会话(setsid); 脱离父生命周期
    bool NewProcessGroup{false};   ///< 子进程自成进程组 → killTree 可整树信号
    bool HideConsole{false};       ///< Windows: CREATE_NO_WINDOW
};

/**
 * @brief 匿名管道(单向字节流, 可移动不可复制).
 */
class pipe {
public:
    pipe() noexcept;
    ~pipe();
    pipe(pipe&& Other) noexcept;
    pipe& operator=(pipe&& Other) noexcept;
    pipe(pipe const&) = delete;
    pipe& operator=(pipe const&) = delete;

    /**
     * @brief 创建匿名管道.
     * @param NonBlockingRead true 时读端非阻塞: 无数据立即返回 WouldBlock
     *        而非阻塞调用线程.
     * @return 有效管道对象; 失败返回 platform_error
     * @note 两端句柄默认均不跨 exec 继承, 子进程端由 spawn 精确传递.
     */
    static std::expected<pipe, platform_error> make(bool NonBlockingRead = false);

    /**
     * @brief 从读端读取数据.
     * @param Buffer 接收缓冲区
     * @return Transferred=0 且 IsEof=true 表示写端已全部关闭;
     *         非阻塞管道当前无数据时返回 WouldBlock
     */
    std::expected<io_result, platform_error> read(std::span<std::byte> Buffer);

    /**
     * @brief 向写端写入数据.
     * @param Data 待写数据
     * @return Transferred 为本次实际写入字节数; IsEof 表示读端已全部关闭
     */
    std::expected<io_result, platform_error> write(std::span<std::byte const> Data);

    /// 关闭读端(对端 write 将得到 IsEof).
    void closeReadEnd() noexcept;
    /// 关闭写端(对端 read 将得到 EOF).
    void closeWriteEnd() noexcept;

    /// 仅供 spawn 层精确控制句柄继承, 不向业务层暴露其他语义.
    [[nodiscard]] intptr_t obtainNativeReadHandle() const noexcept;
    [[nodiscard]] intptr_t obtainNativeWriteHandle() const noexcept;

    [[nodiscard]] bool isReadEndOpen() const noexcept;
    [[nodiscard]] bool isWriteEndOpen() const noexcept;

private:
    class platform_related_pipe;
    std::unique_ptr<platform_related_pipe> PipeState;
};

/**
 * @brief 进程对象(可移动不可复制).
 */
class process {
public:
    process() noexcept;
    ~process();
    process(process&& Other) noexcept;
    process& operator=(process&& Other) noexcept;
    process(process const&) = delete;
    process& operator=(process const&) = delete;

    /**
     * @brief 创建子进程.
     * @param Spec 创建规格
     * @return 有效进程对象; 失败返回 platform_error
     * @note 成功后 Spec 中各管道的子进程端已在父进程侧关闭.
     */
    static std::expected<process, platform_error> spawn(spawn_spec const& Spec);

    /**
     * @brief 非阻塞查询进程是否退出.
     * @return 已退出: 返回 exit_status(并被回收, 后续重复调用返回同一缓存);
     *         仍在运行: nullopt
     */
    std::expected<std::optional<exit_status>, platform_error> tryWait();

    /**
     * @brief 阻塞等待进程退出.
     * @param TimeoutMilliseconds 0 表示无限等待, 其余为毫秒数
     * @return 退出结果; 超时返回 Code=ETIMEDOUT 的 platform_error
     */
    std::expected<exit_status, platform_error> wait(
        u64 TimeoutMilliseconds = InfiniteTimeoutMilliseconds);

    /**
     * @brief 请求终止进程.
     * @param IsForce false: 先礼后兵(Windows 控制台进程组广播 CTRL_BREAK;
     *        POSIX 发 SIGTERM, 3 秒未退再强杀); true: 立即强杀
     *        (Windows TerminateProcess; POSIX SIGKILL)
     * @return 终止信号是否成功发出
     */
    bool terminate(bool IsForce = false);

    /// 立即强制杀死(等价 terminate(true)).
    bool kill() noexcept;

    /**
     * @brief 终止本进程及其整棵后代进程树.
     * @return 信号是否成功发出; 孙代是否全部死亡由调用方用
     *         isProcessRunning 复核
     * @note 依赖 NewProcessGroup(POSIX 整组信号)或进程快照(Win32 Toolhelp32).
     */
    bool killTree();

    /**
     * @brief 本对象进程号(默认构造对象为 InvalidProcessId).
     */
    [[nodiscard]] process_id pid() const noexcept;

    /**
     * @brief 本对象进程是否仍在运行.
     * @note POSIX: 调用会顺便回收已退出的僵尸子进程.
     */
    [[nodiscard]] bool isRunning() const;

    /**
     * @brief 查询本对象进程信息.
     */
    std::expected<process_info, platform_error> query() const;

private:
    class platform_related_process;
    std::unique_ptr<platform_related_process> ProcessState;
};

/**
 * @brief 查询任意进程信息.
 * @param Pid 进程号
 * @return 进程信息; 进程不存在时 Windows 返回 IsRunning=false 的快照,
 *         POSIX 返回 Code=ESRCH 的 platform_error
 */
std::expected<process_info, platform_error> queryProcessInfo(process_id Pid);

/**
 * @brief 枚举系统全部进程.
 * @return 进程信息列表(不含路径与命令行等昂贵字段, 按需再 queryProcessInfo)
 */
std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateProcesses();

/**
 * @brief 任意进程是否存在(非阻塞).
 * @return true 表示进程存在(含 POSIX 僵尸); false 表示不存在或查询失败
 */
bool isProcessRunning(process_id Pid) noexcept;

/**
 * @brief 本进程号.
 */
process_id selfProcessId() noexcept;

/**
 * @brief 非阻塞探测自身标准输入(单次, 不阻塞).
 * @param Buffer 接收缓冲区
 * @return 有数据→Transferred; 无数据→WouldBlock; 对端已全部关闭写端→IsEof
 *         (典型用途: 子进程探测父进程持有的管道写端是否已随父进程退出而关闭)
 */
std::expected<io_result, platform_error> readStandardInputNonBlocking(
    std::span<std::byte> Buffer);

/**
 * @brief 装备"父进程死亡信号"(Linux: prctl(PR_SET_PDEATHSIG, SIGTERM)).
 * @return true 表示内核级保底已生效; Windows/macOS 无等价机制返回 false,
 *         存活判定由心跳 + readStandardInputNonBlocking 的 EOF 兜底
 */
bool armParentDeathSignal() noexcept;

} // namespace pebble::infra::platform

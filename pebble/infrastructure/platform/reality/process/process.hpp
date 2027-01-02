#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/process/process_info.hpp>
#include <infrastructure/platform/common.hpp>

namespace pebble::infra::platform {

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
    std::expected<exit_status, platform_error> wait(u64 TimeoutMilliseconds = InfiniteTimeoutMilliseconds);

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
     * @brief 查询本对象进程元信息(转发 queryProcessInfo;
     *        利用率采样用同模块 sampling.hpp 的接口).
     */
    [[nodiscard]] std::expected<process_info, platform_error> query() const;

private:
    class platform_related_process;
    std::unique_ptr<platform_related_process> ProcessState;
};

/**
 * @brief 本进程号.
 */
process_id getSelfProcessId() noexcept;

/**
 * @brief 非阻塞探测自身标准输入(单次, 不阻塞).
 * @param Buffer 接收缓冲区
 * @return 有数据→Transferred; 无数据→WouldBlock; 对端已全部关闭写端→IsEof
 *         (典型用途: 子进程探测父进程持有的管道写端是否已随父进程退出而关闭)
 */
std::expected<io_result, platform_error> readStandardInputNonBlocking(std::span<std::byte> Buffer);

/**
 * @brief 装备"父进程死亡信号"(Linux: prctl(PR_SET_PDEATHSIG, SIGTERM)).
 * @return true 表示内核级保底已生效; Windows/macOS 无等价机制返回 false,
 *         存活判定由心跳 + readStandardInputNonBlocking 的 EOF 兜底
 */
bool armParentDeathSignal() noexcept;

} // namespace pebble::infra::platform

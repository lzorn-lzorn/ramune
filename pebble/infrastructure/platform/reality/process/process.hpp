// process.hpp —— 跨平台进程生命周期管理公共接口.
//
// 定位: 进程生命周期(创建/等待/终止/进程树终止)的统一封装.
// Windows 后端基于 CreateProcessW/Toolhelp32, POSIX 后端基于 posix_spawn/
// waitpid. 本模块(reality/process)同时承载进程元数据: 元信息保存在
// process 对象自身(其平台状态的基类, 出生快照), 并经 foundation 侵入式
// 红黑树节点挂成进程树(库启动时定格 self 根节点, spawn 时链接子节点);
// 元数据查询走树结构, 只有树外进程与利用率采样才使用系统 API.
// 所有可能失败的 API 返回 std::expected<..., platform_error>, 绝不抛异常.

#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/common.hpp>
#include <infrastructure/platform/reality/process/process_info.hpp>
#include <infrastructure/platform/reality/process/process_tree.hpp>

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

    // ---- 元数据(保存在进程对象自身, 出生快照; 经进程树查询, 零系统调用) ----

    /// 父进程号(树内结构; 根/默认构造对象为 InvalidProcessId).
    [[nodiscard]] process_id parentPid() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->ParentPid;
        }
        return InvalidProcessId;
    }

    /// 可执行文件名.
    [[nodiscard]] std::string_view name() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->Name;
        }
        return {};
    }

    /// 可执行文件完整路径.
    [[nodiscard]] std::string_view imagePath() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->ImagePath;
        }
        return {};
    }

    /// 完整命令行.
    [[nodiscard]] std::string_view commandLine() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->CommandLine;
        }
        return {};
    }

    /// 平台刻度启动时间(仅同平台可比较, 用于校验进程身份).
    [[nodiscard]] u64 startTime() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->StartTime;
        }
        return 0;
    }

    /// 线程数(出生快照; 实时口径用 sampling 接口).
    [[nodiscard]] u32 threadCount() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->ThreadCount;
        }
        return 0;
    }

    /// 调度优先级(出生快照; nice 语义, 平台差异见 process_info).
    [[nodiscard]] i32 priority() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->Priority;
        }
        return 0;
    }

    /// 树内直接子进程数.
    [[nodiscard]] u64 childCount() const noexcept {
        if (impl::process_tree_node const* const Node = getTreeNodeOf(pid())) {
            return Node->ChildCount;
        }
        return 0;
    }

    /**
     * @brief 本对象进程是否仍在运行(结构内缓存的生命状态).
     * @note POSIX: 调用会顺便回收已退出的僵尸子进程.
     */
    [[nodiscard]] bool isRunning() const;

    /**
     * @brief 查询本对象进程元信息(树内进程零系统调用;
     *        利用率采样用同模块 sampling.hpp 的接口).
     */
    [[nodiscard]] std::expected<process_info, platform_error> query() const;

private:
    class platform_related_process;
    std::unique_ptr<platform_related_process> ProcessState;

    /// 树内节点查找(内部助手: 访问器与查询共用).
    [[nodiscard]] static impl::process_tree_node* getTreeNodeOf(process_id Pid) noexcept {
        return impl::process_tree::self().find(Pid);
    }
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

// ipc.hpp —— 跨进程通信组件: 双向通道 / 命名事件 / 跨进程互斥 / SPSC 环形队列.
//
// 定位: 控制面 IPC 完整工具集.
//   * duplex_channel: 双向有序字节流 —— 同进程两端用 makeAnonymousPair
//     (POSIX socketpair / Win32 双匿名管道), 跨进程两端用 create/connect
//     (POSIX Unix domain socket / Win32 命名管道);
//   * wakeup: 跨进程命名唤醒原语(POSIX 命名信号量 / Win32 命名自动复位
//     事件), 配合共享内存环形队列做"生产-等待"模式;
//   * interprocess_mutex: 跨进程互斥 —— POSIX 驻留共享块的 pshared robust
//     互斥锁, Win32 命名互斥体(名称由块名+偏移派生);
//   * spsc_ring: 单生产者单消费者无锁环形队列, 可直接驻留共享内存
//     (前提: 同主机、同工具链、无锁原子, 与 shared_file_mapping 的约定一致).
//
// 所有可能失败的 API 返回 std::expected<..., platform_error>, 绝不抛异常.

#pragma once

#include <atomic>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <foundation/common.hpp> // CacheLineSize
#include <foundation/type.hpp>
#include <infrastructure/platform/os/common.hpp>
#include <infrastructure/platform/os/shared_file_mapping.hpp>

namespace pebble::infra::platform {

/**
 * @brief 双向有序字节流(可移动不可复制).
 */
class duplex_channel {
public:
    duplex_channel() noexcept;
    ~duplex_channel();
    duplex_channel(duplex_channel&& Other) noexcept;
    duplex_channel& operator=(duplex_channel&& Other) noexcept;
    duplex_channel(duplex_channel const&) = delete;
    duplex_channel& operator=(duplex_channel const&) = delete;

    /**
     * @brief 创建同进程双向通道对(两端等价, 各含一读一写).
     * @return (本端, 对端); 失败返回 platform_error
     * @note 匿名通道不可跨进程传递; 跨进程请用 create/connect.
     */
    static std::expected<std::pair<duplex_channel, duplex_channel>, platform_error>
    makeAnonymousPair();

    /**
     * @brief 以服务端身份创建命名通道.
     * @param Name 通道名(仅 [A-Za-z0-9_.-], 其余字符被替换)
     * @return 有效通道; 失败返回 platform_error
     * @note 阻塞直至客户端连接(调用方应在另一侧并行 connect).
     */
    static std::expected<duplex_channel, platform_error> create(std::string_view Name);

    /**
     * @brief 以客户端身份连接命名通道.
     * @param Name 通道名(与 create 相同)
     * @return 有效通道; 失败返回 platform_error
     * @note POSIX 下服务端未就绪时短重试(默认约 5 秒窗口).
     */
    static std::expected<duplex_channel, platform_error> connect(std::string_view Name);

    std::expected<io_result, platform_error> write(std::span<std::byte const> Data);
    std::expected<io_result, platform_error> read(std::span<std::byte> Buffer);

    /// 关闭通道(对端 read 得到 IsEof).
    void close() noexcept;

    [[nodiscard]] bool isOpen() const noexcept;

private:
    class platform_related_channel;
    std::unique_ptr<platform_related_channel> ChannelState;
};

/**
 * @brief 跨进程命名唤醒原语(可移动不可复制).
 * @note 契约仅承诺"被触发后唤醒一个等待者", 不承诺计数语义
 *       (两平台对连续多次 signal 的行为不同: Win32 自动复位事件会合并,
 *       POSIX 信号量会累计).
 */
class wakeup {
public:
    wakeup() noexcept;
    ~wakeup();
    wakeup(wakeup&& Other) noexcept;
    wakeup& operator=(wakeup&& Other) noexcept;
    wakeup(wakeup const&) = delete;
    wakeup& operator=(wakeup const&) = delete;

    /**
     * @brief 创建(或复用已存在的)命名唤醒原语.
     * @param Name 名字(仅 [A-Za-z0-9_.-])
     */
    static std::expected<wakeup, platform_error> create(std::string_view Name);

    /**
     * @brief 打开已存在的命名唤醒原语.
     */
    static std::expected<wakeup, platform_error> open(std::string_view Name);

    /**
     * @brief 触发唤醒, 唤醒一个等待者(自动复位语义).
     */
    bool signal() noexcept;

    /**
     * @brief 等待被触发.
     * @param TimeoutMilliseconds 0 表示无限等待
     * @return true 收到信号; false 超时
     */
    bool wait(u64 TimeoutMilliseconds = InfiniteTimeoutMilliseconds) noexcept;

    [[nodiscard]] bool isOpen() const noexcept;

private:
    class platform_related_wakeup;
    std::unique_ptr<platform_related_wakeup> WakeupState;
};

/**
 * @brief 跨进程互斥量(可移动不可复制).
 */
class interprocess_mutex {
public:
    interprocess_mutex() noexcept;
    ~interprocess_mutex();
    interprocess_mutex(interprocess_mutex&& Other) noexcept;
    interprocess_mutex& operator=(interprocess_mutex&& Other) noexcept;
    interprocess_mutex(interprocess_mutex const&) = delete;
    interprocess_mutex& operator=(interprocess_mutex const&) = delete;

    /**
     * @brief 在共享块内 Offset 处初始化互斥量(块创建方调用).
     * @param Block 已打开的共享块
     * @param Offset 互斥量驻留偏移(必须对齐且不越界)
     * @note POSIX: 互斥量驻留共享内存, 生命周期跟随共享块;
     *       Win32: 实际为命名互斥体, 名称由块名+偏移派生.
     */
    static std::expected<interprocess_mutex, platform_error> makeInBlock(
        shared_file_mapping& Block, usize Offset);

    /**
     * @brief 复用共享块内 Offset 处已初始化的互斥量(其他进程调用).
     */
    static std::expected<interprocess_mutex, platform_error> openInBlock(
        shared_file_mapping& Block, usize Offset);

    /**
     * @brief 打开或创建共享块内 Offset 处的互斥量(监督方调用).
     * @note 供"创建方可能已崩溃"的场景使用: POSIX 语义同 openInBlock
     *       (互斥量驻留共享块, 块不亡锁不亡); Win32 语义同 makeInBlock
     *       (命名互斥体, 已存在则复用, 不存在则创建).
     */
    static std::expected<interprocess_mutex, platform_error> openOrCreateInBlock(
        shared_file_mapping& Block, usize Offset);

    /**
     * @brief 阻塞加锁.
     * @return true 加锁成功; POSIX 上若前持锁者崩溃(EOWNERDEAD)则修复后
     *         返回 true, 调用方须自行校验受保护数据结构完整性
     */
    bool lock() noexcept;

    /**
     * @brief 非阻塞尝试加锁.
     */
    bool tryLock() noexcept;

    void unlock() noexcept;

    [[nodiscard]] bool isValid() const noexcept;

private:
    class platform_related_mutex;
    std::unique_ptr<platform_related_mutex> MutexState;
};

/**
 * @brief 单生产者单消费者无锁环形队列.
 * @tparam ValueType 元素类型(须可平凡赋值)
 * @tparam Capacity 容量, 必须为 2 的幂
 * @note 可驻留共享内存; 内存序: 数据先行于游标(release/acquire).
 */
template <typename ValueType, usize Capacity = 1024>
class spsc_ring {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "spsc_ring: Capacity 必须为 2 的幂");

public:
    /**
     * @brief 尝试入队(仅生产者调用).
     * @return false 表示队列已满
     */
    bool tryPush(ValueType const& Value) noexcept {
        u64 const Write = WritePosition.load(std::memory_order_relaxed);
        if (Write - ReadPositionCache == Capacity) {
            ReadPositionCache = ReadPosition.load(std::memory_order_acquire);
            if (Write - ReadPositionCache == Capacity) {
                return false;
            }
        }
        Slots[Write & (Capacity - 1)] = Value;
        WritePosition.store(Write + 1, std::memory_order_release);
        return true;
    }

    /**
     * @brief 尝试出队(仅消费者调用).
     * @param OutValue 出队元素
     * @return false 表示队列为空
     */
    bool tryPop(ValueType& OutValue) noexcept {
        u64 const Read = ReadPosition.load(std::memory_order_relaxed);
        if (Read == WritePosition.load(std::memory_order_acquire)) {
            return false;
        }
        OutValue = Slots[Read & (Capacity - 1)];
        ReadPosition.store(Read + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool isEmpty() const noexcept {
        return ReadPosition.load(std::memory_order_acquire)
            == WritePosition.load(std::memory_order_acquire);
    }

    [[nodiscard]] usize capacity() const noexcept { return Capacity; }

private:
    alignas(CacheLineSize) std::atomic<u64> WritePosition{0};
    alignas(CacheLineSize) std::atomic<u64> ReadPosition{0};
    alignas(CacheLineSize) u64 ReadPositionCache{0}; // 仅生产者线程/进程访问
    ValueType Slots[Capacity]{};
};

} // namespace pebble::infra::platform

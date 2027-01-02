// spsc_ring.hpp —— SPSC 无锁环形队列(concurrent_buffer 的编译期容量包装).
//
// 定位: 单生产者单消费者无锁环形队列的便捷形态 —— 编译期容量 + 默认
// 构造. 实现完全委托 concurrent_buffer<T, memory::default_allocator<T>,
// ERingBufferPolicy::SPSC>(存储经 foundation 自有内存门面分配, 不直接
// 使用标准库分配器), 不引入任何平台/基础设施依赖. 跨进程共享内存形态
// 见 infrastructure/platform/reality/ipc/ring.hpp 的 shared_spsc_ring(同样基于
// concurrent_buffer, 由 os 模块提供共享块分配器).
//
// 语义: tryPush 失败 = 队满; tryPop 失败/nullopt = 队空; 内存序与
// concurrent_buffer<SPSC> 一致(数据先行于游标, release/acquire).

#pragma once

#include <optional>
#include <type_traits>
#include <utility>

#include <foundation/concurrent/concurrent_buffer.hpp>
#include <foundation/memory/facade/std_allocator.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation {

/**
 * @brief 单生产者单消费者无锁环形队列(进程内, 编译期容量).
 * @tparam T 元素类型(须可移动/可平凡赋值)
 * @tparam Capacity 容量, 必须为 2 的幂(委托 concurrent_buffer 校验)
 */
template <typename T, usize Capacity>
class spsc_ring {
public:
    spsc_ring() : Impl(Capacity) {}

    spsc_ring(spsc_ring const&) = delete;
    spsc_ring& operator=(spsc_ring const&) = delete;
    spsc_ring(spsc_ring&& Other) = default;
    spsc_ring& operator=(spsc_ring&& Other) = default;

    /// 尝试入队(仅生产者调用); false = 队满.
    bool tryPush(T const& Value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        return Impl.tryPush(Value);
    }

    /// 尝试入队(仅生产者调用); false = 队满.
    bool tryPush(T&& Value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        return Impl.tryPush(std::move(Value));
    }

    /// 尝试出队(仅消费者调用); nullopt = 队空.
    std::optional<T> tryPop() noexcept(std::is_nothrow_move_constructible_v<T>) {
        return Impl.tryPop();
    }

    /// 尝试出队(出参形式); false = 队空.
    bool tryPop(T& OutValue) noexcept(std::is_nothrow_move_constructible_v<T>) {
        auto Value = Impl.tryPop();
        if (!Value) {
            return false;
        }
        OutValue = std::move(*Value);
        return true;
    }

    [[nodiscard]] bool isEmpty() const noexcept { return Impl.isEmpty(); }
    [[nodiscard]] bool isFull() const noexcept { return Impl.isFull(); }
    [[nodiscard]] usize getSize() const noexcept { return Impl.getSize(); }
    [[nodiscard]] usize getCapacity() const noexcept { return Impl.getCapacity(); }
    [[nodiscard]] usize capacity() const noexcept { return Impl.getCapacity(); }

private:
    concurrent_buffer<T, memory::default_allocator<T>, ERingBufferPolicy::SPSC> Impl;
};

} // namespace pebble::foundation

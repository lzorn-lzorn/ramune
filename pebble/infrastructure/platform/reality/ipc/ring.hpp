// ring.hpp —— 跨进程共享内存 SPSC 环形队列(进程内形态在 foundation).
//
// 定位: 本模块不重复造轮子, 全部委托 foundation 的 concurrent_buffer
// (ERingBufferPolicy::SPSC 策略, 容量须为 2 的幂):
//   * 进程内形态 spsc_ring<T, Capacity> 位于
//     foundation/concurrent/spsc_ring.hpp;
//   * 本头文件只提供跨进程形态 shared_spsc_ring<T>: 驻留
//     shared_file_mapping 块内, 经 shared_block_allocator(自相对指针)
//     接入 concurrent_buffer 的无锁 SPSC 算法 —— 双方映射基址不同也不
//     受影响.
//
// 跨进程前置条件(与 shared_file_mapping 的约定一致): 同主机双进程、
// 同工具链、std::atomic<usize> 无锁; 单生产者单消费者各占一端. 环对象
// 随共享块存活(不析构, 块卸载即消亡); 创建方崩溃残留的旧块由
// createSharedFileMapping 的复用语义接管, 上层自行做代数/版本校验.

#pragma once

#include <atomic>
#include <cerrno>
#include <expected>
#include <new>

#include <foundation/common.hpp>
#include <foundation/concurrent/concurrent_buffer.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/common.hpp>
#include <infrastructure/platform/reality/ipc/shared_file_mapping.hpp>

namespace pebble::infra::platform {

namespace impl {

/// 共享环头魔数("SHR1" 小端), 打开方据此校验块内容为环.
inline constexpr u32 SharedRingMagic = 0x31524853u;

/**
 * @brief 驻留共享块的环形队列头(块内偏移自描述, 双方同布局).
 */
struct shared_ring_header {
    u32 Magic{SharedRingMagic};
    u32 Capacity{0};
};

/**
 * @brief 自相对指针: 以"相对自身地址的字节偏移"存储目标地址.
 *
 * 动机: 同一 shared_file_mapping 在两个进程中的映射基址通常不同, 普通
 * 指针跨进程失效; 自相对偏移与映射地址无关. 复制/移动/赋值时按"保持
 * 指向同一对象"重定位(rebasing copy), 因此可以安全地驻留共享内存并随
 * allocator 拷贝传播. 0 偏移表示空指针.
 */
template <typename T>
class offset_ptr {
public:
    using element_type = T;

    offset_ptr() noexcept = default;
    offset_ptr(std::nullptr_t) noexcept : Offset(0) {}

    offset_ptr(offset_ptr const& Other) noexcept {
        if (Other.Offset != 0) {
            setAddress(Other.get());
        }
    }
    offset_ptr& operator=(offset_ptr const& Other) noexcept {
        if (this != &Other) {
            if (Other.Offset != 0) {
                setAddress(Other.get());
            } else {
                Offset = 0;
            }
        }
        return *this;
    }
    offset_ptr(offset_ptr&& Other) noexcept {
        if (Other.Offset != 0) {
            setAddress(Other.get());
        }
        Other.Offset = 0;
    }
    offset_ptr& operator=(offset_ptr&& Other) noexcept {
        if (this != &Other) {
            if (Other.Offset != 0) {
                setAddress(Other.get());
            } else {
                Offset = 0;
            }
            Other.Offset = 0;
        }
        return *this;
    }

    /// 将本指针重定位为指向绝对地址 Addr(仅创建方在自身地址空间调用).
    void setAddress(T* Addr) noexcept {
        Offset = reinterpret_cast<u8*>(Addr) - reinterpret_cast<u8*>(this);
    }

    [[nodiscard]] T* get() const noexcept {
        if (Offset == 0) {
            return nullptr;
        }
        u8* const Self = reinterpret_cast<u8*>(const_cast<offset_ptr*>(this));
        return reinterpret_cast<T*>(Self + Offset);
    }
    [[nodiscard]] T& operator*() const noexcept { return *get(); }
    [[nodiscard]] T* operator->() const noexcept { return get(); }
    [[nodiscard]] T& operator[](usize Index) const noexcept { return get()[Index]; }
    [[nodiscard]] explicit operator bool() const noexcept { return Offset != 0; }

    offset_ptr& operator=(std::nullptr_t) noexcept {
        Offset = 0;
        return *this;
    }
    friend bool operator==(offset_ptr const& Ptr, std::nullptr_t) noexcept {
        return Ptr.Offset == 0;
    }
    friend bool operator!=(offset_ptr const& Ptr, std::nullptr_t) noexcept {
        return Ptr.Offset != 0;
    }

private:
    i64 Offset{0}; ///< 相对自身地址的字节偏移(0 = 空)
};

/**
 * @brief 共享块分配器: 把 concurrent_buffer 的槽位存储引导到共享块的
 *        固定位置, 使 concurrent_buffer 对象可整体驻留共享内存.
 * @note 仅在创建方构造期间消费一次 CreateBase(绝对地址), 之后共享块内
 *       不再留存任何绝对指针; deallocate 为空操作(槽位随块消亡).
 */
template <typename T>
class shared_block_allocator {
public:
    using value_type = T;
    using pointer = offset_ptr<T>;

    shared_block_allocator() noexcept = default;

    /// 仅创建方使用: 传入槽位块在创建方地址空间中的绝对地址.
    explicit shared_block_allocator(T* CreateBase) noexcept : CreateBase(CreateBase) {}

    [[nodiscard]] pointer allocate(usize /*Count*/) {
        if (CreateBase != nullptr) {
            Chunk.setAddress(CreateBase);
            CreateBase = nullptr; // 仅创建期消费一次, 不留绝对地址于共享块
        }
        return Chunk;
    }
    void deallocate(pointer /*Ptr*/, usize /*Count*/) noexcept {
        // 槽位驻留共享块, 随块统一释放
    }

    friend bool operator==(shared_block_allocator const&,
                           shared_block_allocator const&) noexcept {
        return true; // 无状态(创建期载荷之外), 任意实例等价
    }
    friend bool operator!=(shared_block_allocator const& A,
                           shared_block_allocator const& B) noexcept {
        return !(A == B);
    }

private:
    offset_ptr<T> Chunk;    ///< 槽位块(自相对)
    T* CreateBase{nullptr}; ///< 仅创建方消费一次的绝对地址
};

} // namespace impl

/// 驻留共享内存的 SPSC 环类型(concurrent_buffer + 共享块分配器).
template <typename T>
using shared_spsc_ring = foundation::concurrent_buffer<
    T, impl::shared_block_allocator<T>, foundation::ERingBufferPolicy::SPSC>;

/**
 * @brief 在共享块 Offset 处创建跨进程 SPSC 环(创建方调用一次).
 * @param Block 已创建的共享块(createSharedFileMapping)
 * @param Offset 环起点偏移(须对齐 alignof(shared_spsc_ring<T>))
 * @param Capacity 容量, 必须为 2 的幂
 * @return 可直接使用的环指针(驻留 Block 映射内); 失败返回 platform_error
 * @note 布局: [shared_ring_header][concurrent_buffer 对象][槽位] 三区连续;
 *       环对象不析构, 随共享块存活; 打开方用 openSharedSpscRing 经相同
 *       布局计算直接复用.
 * @note shared_spsc_ring 不可移动/析构(驻留块内), getLinearizeViews 等
 *       依赖原始指针算术的接口不适用于跨进程形态.
 */
template <typename T>
std::expected<shared_spsc_ring<T>*, platform_error>
makeSharedSpscRing(shared_file_mapping& Block, usize Offset, usize Capacity) {
    static_assert(std::atomic<usize>::is_always_lock_free,
                  "shared_spsc_ring: std::atomic<usize> 必须无锁(跨进程共享内存前提)");
    using ring_type = shared_spsc_ring<T>;
    constexpr usize RingAlignment = alignof(ring_type);

    if (!Block.isOpen()) {
        return std::unexpected(platform_error{EINVAL, "共享块未映射"});
    }
    if (Offset > Block.Size || Offset % RingAlignment != 0) {
        return std::unexpected(platform_error{EINVAL, "偏移未按环对齐要求对齐或越界"});
    }
    if (Capacity == 0 || !pebble::isPowerOfTwo(Capacity)) {
        return std::unexpected(platform_error{EINVAL, "容量必须为 2 的幂"});
    }

    usize const HeaderEnd = Offset + sizeof(impl::shared_ring_header);
    usize const RingOffset = pebble::alignUp(HeaderEnd, RingAlignment);
    usize const SlotsOffset = pebble::alignUp(RingOffset + sizeof(ring_type), alignof(T));
    usize const Required = SlotsOffset + Capacity * sizeof(T);
    if (HeaderEnd > Block.Size || Required > Block.Size) {
        return std::unexpected(platform_error{EINVAL, "共享块不足以容纳环形队列"});
    }

    u8* const Base = static_cast<u8*>(Block.Base);
    auto* Header = new (Base + Offset)
        impl::shared_ring_header{impl::SharedRingMagic, static_cast<u32>(Capacity)};
    (void)Header;
    auto* Slots = reinterpret_cast<T*>(Base + SlotsOffset);
    return new (Base + RingOffset)
        ring_type(Capacity, impl::shared_block_allocator<T>{Slots});
}

/**
 * @brief 打开共享块 Offset 处已创建的跨进程 SPSC 环(其他进程调用).
 * @param Block 已打开的共享块(openSharedFileMapping, 与创建方同一路径)
 * @param Offset 与创建时相同的环起点偏移
 * @return 环指针; 块无效/头魔数不匹配/尺寸不足时返回 nullptr
 */
template <typename T>
shared_spsc_ring<T>* openSharedSpscRing(shared_file_mapping& Block, usize Offset) {
    static_assert(std::atomic<usize>::is_always_lock_free,
                  "shared_spsc_ring: std::atomic<usize> 必须无锁(跨进程共享内存前提)");
    using ring_type = shared_spsc_ring<T>;
    constexpr usize RingAlignment = alignof(ring_type);

    if (!Block.isOpen() || Offset > Block.Size || Offset % RingAlignment != 0) {
        return nullptr;
    }
    usize const HeaderEnd = Offset + sizeof(impl::shared_ring_header);
    usize const RingOffset = pebble::alignUp(HeaderEnd, RingAlignment);
    usize const SlotsOffset = pebble::alignUp(RingOffset + sizeof(ring_type), alignof(T));
    if (HeaderEnd > Block.Size || RingOffset + sizeof(ring_type) > Block.Size) {
        return nullptr;
    }

    u8* const Base = static_cast<u8*>(Block.Base);
    auto const* Header = reinterpret_cast<impl::shared_ring_header const*>(Base + Offset);
    if (Header->Magic != impl::SharedRingMagic || Header->Capacity == 0
        || !pebble::isPowerOfTwo(Header->Capacity)) {
        return nullptr;
    }
    // 槽位按头中 Capacity 校验不越界
    usize const SlotsEnd = SlotsOffset + static_cast<usize>(Header->Capacity) * sizeof(T);
    if (SlotsEnd > Block.Size) {
        return nullptr;
    }
    return reinterpret_cast<ring_type*>(Base + RingOffset);
}

} // namespace pebble::infra::platform

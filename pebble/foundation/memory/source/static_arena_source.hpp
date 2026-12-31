//
// static_arena_source.hpp — 静态/栈上固定缓冲来源
//
// 把一段编译期已知(或调用方持有)的连续缓冲注册为来源: acquireSegment 在
// 缓冲内单调推进, releaseSegment 是 no-op, reset() 整体回卷。
// 零 syscall —— 帧分配器/嵌入式场景的零成本底料。
//

#pragma once

#include <array>
#include <foundation/type.hpp>

#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/basics.hpp>

namespace pebble::foundation::memory {

class static_arena_source {
public:
    constexpr static_arena_source() = default;

    explicit constexpr static_arena_source(std::byte* Data, usize Capacity) noexcept
        : Data(Data), Capacity(Capacity) {}

    // CTAD: static_arena_source{ptr, bytes}
    constexpr static_arena_source(void* Data, usize Capacity) noexcept
        : Data(static_cast<std::byte*>(Data)), Capacity(Capacity) {}

    [[nodiscard]] segment acquireSegment(usize MinBytes, usize Align) noexcept {
        if (!Data || Cursor > Capacity) return {};
        usize const Offset = alignUp(Cursor, Align);
        if (Offset > Capacity || MinBytes > Capacity - Offset) return {};
        segment Seg{Data + Offset, Capacity - Offset, this};
        Cursor = Capacity;  // 整段交出(静态缓冲只有一段)
        return Seg;
    }

    constexpr void releaseSegment(segment) noexcept {}  // 静态缓冲: 不归还 OS

    [[nodiscard]] constexpr usize granularity() const noexcept { return 16; }

    // 整体回卷(仅当所有段不再使用时调用)
    constexpr void reset() noexcept { Cursor = 0; }

    [[nodiscard]] constexpr usize capacity() const noexcept { return Capacity; }
    [[nodiscard]] constexpr usize used() const noexcept { return Cursor; }

private:
    std::byte* Data{};
    usize      Capacity{};
    usize      Cursor{};
};

/**
 * @brief 自带存储的静态缓冲来源(CTAD 便捷型)。
 * 不可拷贝(内部 Source 指向自身 Storage); 作来源时要么由策略按值默认构造
 * (自持存储), 要么用 static_arena_source 引用外部缓冲。
 * @note 组合而非继承: 基类先于成员构造, 若在基类初始化列表中读取成员
 *       Storage 会访问未构造对象(UB); 成员按声明顺序构造后转发接口即安全。
 * @code bump_strategy<static_arena<64*1024>> bump;   // 自持 64KB 栈式分配
 */
template<usize N>
class static_arena {
public:
    // 声明顺序即初始化顺序: Storage 先构造, 再以其地址构造 Source
    static_arena() noexcept : Storage{}, Source(Storage.data(), N) {}

    // 转发 static_arena_source 接口(满足 segment_source concept)
    [[nodiscard]] segment acquireSegment(usize MinBytes, usize Align) noexcept {
        return Source.acquireSegment(MinBytes, Align);
    }
    constexpr void releaseSegment(segment Seg) noexcept { Source.releaseSegment(Seg); }
    [[nodiscard]] constexpr usize granularity() const noexcept { return Source.granularity(); }
    constexpr void reset() noexcept { Source.reset(); }
    [[nodiscard]] constexpr usize capacity() const noexcept { return Source.capacity(); }
    [[nodiscard]] constexpr usize used() const noexcept { return Source.used(); }

    static_arena(const static_arena&)            = delete;
    static_arena& operator=(const static_arena&) = delete;

private:
    alignas(16) std::array<std::byte, N> Storage{};
    static_arena_source                  Source;
};

} // namespace pebble::foundation::memory

//
// segment.hpp — 内存来源层(Source)与段(segment)抽象
//
// 核心解耦点: 分配算法(策略)只认识"段", 从不关心段的出处 —— 段可以来自
// OS 页、静态缓冲、栈上区间或任意多个不连续区间。策略与来源之间经
// segment_source concept 沟通, 无虚函数、无运行时多态开销。
//

#pragma once

#include <concepts>
#include <type_traits>

#include <foundation/type.hpp>

namespace pebble::foundation::memory {

/**
 * @brief 一段连续、可被策略细分的地址空间(来源的返回单位)。
 * @note Base 保证满足 acquireSegment 请求的对齐(通常为页对齐);
 *       段之间不保证连续 —— 策略合并空闲区间只允许在同一段内进行。
 */
struct segment {
    std::byte* Base  = nullptr;  // 段起始
    usize      Size  = 0;        // 段字节数
    void*      Owner = nullptr;  // 来源私有标识(releaseSegment 时回传)

    [[nodiscard]] bool isValid() const noexcept { return Base != nullptr && Size != 0; }
    void reset() noexcept { Base = nullptr; Size = 0; Owner = nullptr; }
};

/**
 * @brief 内存来源 concept: "给我一段可细分的内存 / 整段还给你"。
 * @note granularity() 是该来源产出的最小对齐粒度(页来源=系统页, 静态缓冲=16)。
 */
template<class Source>
concept segment_source = requires(Source& SegmentSource, segment Seg, usize Bytes, usize Align) {
    { SegmentSource.acquireSegment(Bytes, Align) } -> std::same_as<segment>;
    SegmentSource.releaseSegment(Seg);
    { SegmentSource.granularity() } -> std::same_as<usize>;
};

} // namespace pebble::foundation::memory

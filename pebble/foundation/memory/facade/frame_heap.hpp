//
// frame_heap.hpp — 基于游戏帧的内存分配器门面(默认装配别名)
//
// frame_allocator<os_source, heap> 的便捷别名: 每线程双缓冲 bump + 溢出兜底
// 到通用堆。用法:
//   frame_heap::bind(&heap::instance(), 4MB);   // 可选: 自定义 slab
//   frame_heap::beginFrame(Frame);
//   void* Ptr = frame_heap::allocate(Bytes);
//   ... 帧驱动按 fence 决定回收时机 ...
//   frame_heap::reset();                        // 回收非活跃缓冲
//

#pragma once

#include <foundation/type.hpp>

#include <foundation/memory/frame/frame_allocator.hpp>
#include <foundation/memory/facade/heap.hpp>
#include <foundation/memory/source/os_source.hpp>
#include <foundation/memory/source/static_arena_source.hpp>

namespace pebble::foundation::memory {

using frame_heap = frame_allocator<os_source, heap, 2>;

// 便捷: 静态缓冲帧堆(零 syscall, 适合嵌入式/受控内存预算)
template<usize SlabBytes>
using static_frame_heap = frame_allocator<static_arena<SlabBytes>, heap, 2>;

} // namespace pebble::foundation::memory

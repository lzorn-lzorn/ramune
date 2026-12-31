//
// strategy.hpp — 策略层 concept(算法层与来源层、组合层之间的全部契约)
//
// 设计要点(与旧实现的最大差异):
//   * 全模块不使用虚函数 —— 所有可替换组件经 concept + 模板约束, 热路径
//     编译期扁平化, 零间接调用;
//   * 分配算法(策略)只依赖 alloc_strategy 描述的操作集, 与内存出处无关;
//   * 可选能力(reset/walk)以 requires 探测, 组合器按能力自适应装配。
//

#pragma once

#include <concepts>
#include <span>
#include <type_traits>

#include <foundation/type.hpp>

#include <foundation/memory/core/hints.hpp>

namespace pebble::foundation::memory {

/**
 * @brief 分配策略 concept —— 一段/多段内存上的细分算法。
 *        allocate 失败返回 nullptr; deallocate 的 Size/Align 为调用方声明的
 *        尺寸(策略内部必须能经 isOwnerOf() 归属校验, 不信任调用方)。
 */
template<class Strategy>
concept alloc_strategy = requires(Strategy& Alloc, void* Ptr, usize Size, usize Align, alloc_hints const& Hints) {
    { Alloc.allocate(Size, Align, Hints) } -> std::same_as<void*>;
    { Alloc.deallocate(Ptr, Size, Align) } -> std::same_as<void>;
    { Alloc.usableSize(Ptr) } -> std::same_as<usize>;
    { Alloc.isOwnerOf(Ptr) } -> std::same_as<bool>;
};

// 门面级分配器: 与策略同契约(heap/fallback 等按此约束)
template<class Strategy>
concept allocator = alloc_strategy<Strategy>;

// 可选: 整体回收(栈式/池式策略提供)
template<class Strategy>
concept resettable = requires(Strategy& Alloc) {
    { Alloc.reset() } -> std::same_as<void>;
};

// 可选: 遍历在用块(GC 标记/扫描的堆视图)
template<class Strategy>
concept walkable = requires(Strategy& Alloc, void(*Visitor)(void*, usize, void*), void* Context) {
    Alloc.walk(Visitor, Context);
};

/**
 * @brief 中央池 concept —— thread_cache(线程局部堆)对其后端的唯一要求。
 *        按批量取/还块 + 指针反查, 与具体 span/页表实现无关。
 */
template<class Central>
concept central_pool = requires(Central& Pool, u16 ClassIndex, std::span<void*> Out, u32 Max, void* Block) {
    { Pool.doFetchBatch(ClassIndex, Out, Max) } -> std::same_as<u32>;
    { Pool.doReturnBatch(ClassIndex, Block, u32{1}) } -> std::same_as<void>;
    { Pool.probeBlock(Block) } -> std::same_as<block_info>;
    { Pool.getClassBlockSize(ClassIndex) } -> std::same_as<u32>;
};

} // namespace pebble::foundation::memory

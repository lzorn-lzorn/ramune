//
// bump_strategy.hpp — 栈式分配策略(LIFO bump)
//
// 只依赖 segment_source: 段可来自 OS 页、静态缓冲、栈上区间或任意多段列表。
// 无逐块释放、无 per-block 头; 支持嵌套 mark/release 回卷与 reset 整体回收。
// RetainSegments=true 时回收只回卷游标(段长期驻留, 零 syscall 复用);
// false 时被回卷的段整段归还来源。
//

#pragma once

#include <utility>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::memory {

// 模板参数 SegmentSource(段来源类型)与成员 Source(来源实例)不同名:
// 同名成员会在类作用域遮蔽模板参数([temp.local]), 破坏约束与类型引用。
template<segment_source SegmentSource, bool RetainSegments = true>
class bump_strategy {
    struct segment_node {
        segment Seg{};
        usize   Cursor{};
        segment_node* Next{};
    };

public:
    /** @brief 不透明回卷句柄(严格 LIFO, 同栈内配对) */
    struct bump_mark {
        segment_node const* Seg{};
        usize               Cursor{};
    };

    explicit bump_strategy(usize ChunkHint = 4 * 1024 * 1024) : ChunkHint(ChunkHint) {}
    explicit bump_strategy(SegmentSource Source, usize ChunkHint = 4 * 1024 * 1024)
        : Source(std::move(Source)), ChunkHint(ChunkHint) {}

    void setChunkHint(usize Hint) noexcept { ChunkHint = Hint; }

    bump_strategy(bump_strategy const&)            = delete;
    bump_strategy& operator=(bump_strategy const&) = delete;

    ~bump_strategy() { destroyAll(); }

    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& = {}) {
        if (Size == 0) [[unlikely]] return nullptr;
        if (segment_node* Node = Cur) [[likely]] {
            usize const Offset = alignUp(Node->Cursor, Align);
            if (Offset <= Node->Seg.Size && Size <= Node->Seg.Size - Offset) [[likely]] {
                Node->Cursor = Offset + Size;
                return Node->Seg.Base + Offset;
            }
        }
        return grow(Size, Align);
    }

    // 栈式: 无逐块释放(整体 reset/release 回收)
    void deallocate(void*, usize, usize) noexcept {}

    // 栈式: 无 per-block 元数据, 不可反查尺寸
    [[nodiscard]] usize usableSize(void*) const noexcept { return 0; }

    [[nodiscard]] bool isOwnerOf(void const* Ptr) const noexcept {
        for (segment_node* Node = Head; Node; Node = Node->Next) {
            auto const* Base = Node->Seg.Base;
            if (Ptr >= Base && Ptr < Base + Node->Seg.Size) return true;
        }
        return false;
    }

    /** @brief 整体回收(清空栈, 保留/归还段取决于 RetainSegments) */
    void reset() noexcept {
        if constexpr (RetainSegments) {
            for (segment_node* Node = Head; Node; Node = Node->Next) Node->Cursor = 0;
            Cur = Head;
        } else {
            releaseSegmentsAfter(nullptr);
        }
    }

    [[nodiscard]] bump_mark mark() const noexcept {
        return Cur ? bump_mark{Cur, Cur->Cursor} : bump_mark{nullptr, 0};
    }

    /** @brief 回卷到 Mark(其后的分配全部作废) */
    void release(bump_mark Mark) noexcept {
        if (!Head) return;
        if (!Mark.Seg) [[unlikely]] { reset(); return; }

        segment_node* Anchor = Head;
        while (Anchor && Anchor != Mark.Seg) Anchor = Anchor->Next;
        if (!Anchor) [[unlikely]] { reset(); return; }

        if constexpr (RetainSegments) {
            // 链保持: 回卷点游标复原, 其后段清零供复用
            Anchor->Cursor = Mark.Cursor;
            for (segment_node* Node = Anchor->Next; Node; Node = Node->Next) Node->Cursor = 0;
            Cur = Anchor;
        } else {
            releaseSegmentsAfter(Anchor);  // 归还 Anchor 之后的段
            Cur = Anchor;
            Anchor->Cursor = Mark.Cursor;
        }
    }

    [[nodiscard]] usize retainedBytes() const noexcept {
        usize Total = 0;
        for (segment_node* Node = Head; Node; Node = Node->Next) Total += Node->Seg.Size;
        return Total;
    }

private:
    [[nodiscard]] void* grow(usize Size, usize Align) {
        if constexpr (RetainSegments) {
            // 复用链上已清零的保留段
            if (Cur) {
                for (segment_node* Node2 = Cur->Next; Node2; Node2 = Node2->Next) {
                    if (Node2->Cursor != 0) continue;
                    usize const Offset = alignUp(usize{0}, Align);
                    if (Offset <= Node2->Seg.Size && Size <= Node2->Seg.Size - Offset) {
                        Cur = Node2;
                        Node2->Cursor = Offset + Size;
                        return Node2->Seg.Base + Offset;
                    }
                }
            }
        }

        usize const Want = std::max(ChunkHint, alignUp(Size, Align) + Align - 1);
        segment Seg = Source.acquireSegment(Want, std::max(Align, Source.granularity()));
        if (!Seg.isValid()) return nullptr;

        segment_node* Node = static_cast<segment_node*>(allocateMetadata(sizeof(segment_node)));
        if (!Node) [[unlikely]] {
            Source.releaseSegment(Seg);
            return nullptr;
        }
        Node->Seg = Seg;
        Node->Cursor = 0;
        Node->Next = nullptr;
        if (Tail) Tail->Next = Node;
        else Head = Node;
        Tail = Node;
        Cur = Node;

        usize const Offset = alignUp(usize{0}, Align);
        if (Offset > Seg.Size || Size > Seg.Size - Offset) [[unlikely]] return nullptr;
        Node->Cursor = Offset + Size;
        return Seg.Base + Offset;
    }

    // RetainSegments=false 专用: 摘除 Anchor 之后(不含 Anchor)的段并归还
    void releaseSegmentsAfter(segment_node* Anchor) noexcept {
        segment_node* Node = Anchor ? Anchor->Next : Head;
        if (Anchor) Anchor->Next = nullptr;
        while (Node) {
            segment_node* Next = Node->Next;
            Source.releaseSegment(Node->Seg);
            freeMetadata(Node);
            Node = Next;
        }
        Cur = Anchor;
        Tail = Anchor;
        if (!Anchor) Head = nullptr;
        if (Anchor) Anchor->Cursor = 0;
    }

    void destroyAll() noexcept {
        segment_node* Node = Head;
        while (Node) {
            segment_node* Next = Node->Next;
            Source.releaseSegment(Node->Seg);
            freeMetadata(Node);
            Node = Next;
        }
        Head = Cur = Tail = nullptr;
    }

    SegmentSource  Source{};
    usize          ChunkHint;
    segment_node*  Head{};
    segment_node*  Cur{};
    segment_node*  Tail{};
};

} // namespace pebble::foundation::memory

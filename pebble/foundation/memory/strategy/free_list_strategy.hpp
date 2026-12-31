//
// free_list_strategy.hpp — 堆式分配策略(任意顺序分配/释放 + 地址序合并)
//
// 通用自由链: 空闲块头 32B 内嵌于块首, 空闲链按地址升序, 释放时与相邻
// 空闲块合并(coalesce), 整段空闲即归还来源。**合并只发生在同一段内**
// (按 segBase 判定), 因此天然支持多段不连续来源。
// 线程安全: 单自旋锁(中/大对象路径, 热路径由上层线程缓存吸收)。
//
// 布局(已分配块): [free_block 32B @ 块基址][前导碎片 sliver][u64 偏移字 @
//   user-8][user]。偏移字记录 user - 块基址(含 sliver), 由分配侧写入;
//   deallocate/usableSize/isOwnerOf 读偏移字恢复块头 —— **无需调用方尺寸/
//   对齐**(偏移超出 [40, 32MB] 视为损坏/陌生指针, 拒绝操作)。块大小按
//   MinAlign 对齐, 链上块基址恒保持 MinAlign 对齐; 任意 Align 请求经
//   sliver 吸收对齐, 不要求块基址本身满足 Align。
//
// 契约: Align 为 2 的幂, 且 alignof(free_block)(8) ≤ Align ≤ 16MB
//   (MaxTrackedOffset/2); 偏移字上限 32MB 覆盖 sliver + 对齐 pad 的最大组合,
//   Align 再大将超出偏移字可表示范围(释放/反查失效), 分配侧直接拒绝。
//

#pragma once

#include <functional>
#include <mutex>
#include <utility>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::memory {

template<segment_source SegmentSource, usize MinAlign = 16>
class free_list_strategy {
public:
    explicit free_list_strategy(usize ChunkHint = 4 * 1024 * 1024) : ChunkHint(ChunkHint) {}
    // 接收外部来源实例(如已注册多段不连续区间的 segment_list_source)
    explicit free_list_strategy(SegmentSource Source, usize ChunkHint = 4 * 1024 * 1024)
        : Source(std::move(Source)), ChunkHint(ChunkHint) {}

    free_list_strategy(free_list_strategy const&)            = delete;
    free_list_strategy& operator=(free_list_strategy const&) = delete;

    ~free_list_strategy() { destroyAll(); }

    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& = {}) {
        if (Size == 0 || Align < alignof(free_block) || Align > MaxTrackedOffset / 2) [[unlikely]] {
            return nullptr;
        }

        for (;;) {
            {
                std::lock_guard Guard(Lock);
                // 首个能对齐服务的块: 前导碎片(sliver)作为块内死空间吸收 ——
                // 用户指针 = 块基址 + Sliver + alignUp(40, Align), 恒满足 Align;
                // 偏移字记录用户指针 - 块基址(含 Sliver), 释放侧据此还原块头。
                for (free_block* Block = Head; Block; Block = Block->Next) {
                    auto* Base = reinterpret_cast<std::byte*>(Block);
                    usize const Sliver = usize(
                        alignUp(reinterpret_cast<u64>(Base), Align) - reinterpret_cast<u64>(Base));
                    usize const Offset = Sliver + alignUp(HeaderSize + sizeof(u64), Align);
                    usize const Need   = alignUp(Offset + Size, MinAlign);   // 链基址保持对齐
                    if (Block->Size < Need) continue;

                    if (Block->Size - Need >= MinBlockBytes) {
                        // 尾部拆分: 剩余插回(按地址序)
                        auto* Rest = reinterpret_cast<free_block*>(Base + Need);
                        Rest->Size = Block->Size - Need;
                        Rest->Seg = Block->Seg;
                        unlinkLocked(Block);
                        insertSortedLocked(Rest);
                        Block->Size = Need;   // 记录本次实际占用(释放侧合并边界依据)
                        *reinterpret_cast<u64*>(Base + Offset - sizeof(u64)) = Offset;
                        return Base + Offset;
                    }
                    unlinkLocked(Block);
                    // 整块取用: 保持 Size 原值 —— 碎尾(<MinBlockBytes)并入占用区,
                    // 释放时块边界精确覆盖到段尾, "Block->Size == Seg->Size" 的
                    // 整段空闲判定才可能成立(段才能真正归还来源); 若收缩为 Need,
                    // 碎尾永久丢失, 完全空闲的段也永远无法归还。
                    *reinterpret_cast<u64*>(Base + Offset - sizeof(u64)) = Offset;
                    return Base + Offset;
                }
            }
            // 无可用块: 取新段(锁外 syscall)后重试。Align ≤ 来源粒度时新段基址
            // 天然满足 Align(Sliver=0); 更高对齐须为最坏前导碎片(Sliver < Align)
            // 预留预算, 否则新段大概率仍无法服务本次请求, 陷入反复取段的
            // 概率性重试(段被逐个吞入空闲链, 内存只增不减)。
            usize const SliverBudget = Align > Source.granularity() ? Align : 0;
            usize const Want = std::max(ChunkHint,
                alignUp(HeaderSize + sizeof(u64), Align) + Size + MinBlockBytes + SliverBudget);
            segment Seg = Source.acquireSegment(Want, std::max(Align, MinAlign));
            if (!Seg.isValid()) return nullptr;
            if (!registerSegment(Seg)) {
                Source.releaseSegment(Seg);
                return nullptr;
            }
        }
    }

    void deallocate(void* Ptr, usize Size, usize Align) noexcept {
        if (!Ptr) return;
        (void)Size;
        (void)Align;
        // 偏移字恢复块头: 不信任调用方尺寸/对齐
        u64 const Offset = *reinterpret_cast<u64 const*>(static_cast<std::byte const*>(Ptr) - sizeof(u64));
        if (Offset < HeaderSize + sizeof(u64) || Offset > MaxTrackedOffset) return;  // 损坏/陌生指针
        auto* Block = reinterpret_cast<free_block*>(static_cast<std::byte*>(Ptr) - Offset);

        segment ToRelease{};
        {
            std::lock_guard Guard(Lock);
            // 1) 先按地址序插回空闲链(分配时块的链指针已清零)
            insertSortedLocked(Block);

            // 2) 与前驱相邻空闲块合并(同段)
            if (free_block* Prev = Block->Prev;
                Prev && Prev->Seg == Block->Seg &&
                reinterpret_cast<std::byte*>(Prev) + Prev->Size == reinterpret_cast<std::byte*>(Block)) {
                Prev->Size += Block->Size;
                unlinkLocked(Block);
                Block = Prev;
            }
            // 3) 与后继相邻空闲块合并(同段)
            if (free_block* Next = Block->Next;
                Next && Next->Seg == Block->Seg &&
                reinterpret_cast<std::byte*>(Block) + Block->Size == reinterpret_cast<std::byte*>(Next)) {
                Block->Size += Next->Size;
                unlinkLocked(Next);
            }

            // 4) 整段空闲 → 归还来源(锁外 syscall)
            if (Block->Size == Block->Seg->Size) {
                unlinkLocked(Block);
                ToRelease = *Block->Seg;
                unregisterSegmentLocked(Block->Seg);
            }
        }
        if (ToRelease.isValid()) Source.releaseSegment(ToRelease);
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept {
        if (!Ptr) return 0;
        u64 const Offset = *reinterpret_cast<u64 const*>(static_cast<std::byte const*>(Ptr) - sizeof(u64));
        if (Offset < HeaderSize + sizeof(u64) || Offset > MaxTrackedOffset) return 0;
        auto const* Block = reinterpret_cast<free_block const*>(
            static_cast<std::byte const*>(Ptr) - Offset);
        return Block->Size - Offset;
    }

    [[nodiscard]] bool isOwnerOf(void const* Ptr) const noexcept {
        if (!Ptr) return false;
        u64 const Offset = *reinterpret_cast<u64 const*>(static_cast<std::byte const*>(Ptr) - sizeof(u64));
        if (Offset < HeaderSize + sizeof(u64) || Offset > MaxTrackedOffset) return false;
        auto const* Candidate = reinterpret_cast<std::byte const*>(Ptr) - Offset;
        for (segment_node const* Node = Segments; Node; Node = Node->Next) {
            auto const* Base = Node->Seg.Base;
            if (Candidate >= Base && Candidate < Base + Node->Seg.Size) return true;
        }
        return false;
    }

    // 整体回收(契约: 调用时无存活分配)
    void reset() noexcept {
        std::lock_guard Guard(Lock);
        Head = nullptr;
        segment_node* Node = Segments;
        while (Node) {
            segment_node* Next = Node->Next;
            Source.releaseSegment(Node->Seg);
            freeMetadata(Node);
            Node = Next;
        }
        Segments = nullptr;
    }

    // GC 辅助: 遍历全部空闲区间(活跃区间 = 段 - 空闲区间, 由上层求补)
    template<class Visitor>
    void walkFree(Visitor&& Callback) noexcept {
        std::lock_guard Guard(Lock);
        for (free_block* Block = Head; Block; Block = Block->Next) {
            Callback(reinterpret_cast<void*>(Block), Block->Size);
        }
    }

private:
    struct free_block {
        usize      Size{};   // 含头/偏移字/填充的总字节数
        free_block* Prev{};
        free_block* Next{};
        segment*   Seg{};    // 属主段(合并判定用)
    };
    struct segment_node {
        segment  Seg{};
        segment_node* Next{};
    };

    static constexpr usize HeaderSize       = sizeof(free_block);          // 32
    static constexpr usize MinBlockBytes    = HeaderSize + MinAlign;       // 最小空闲块
    static constexpr usize MaxTrackedOffset = usize{1} << 25;              // 偏移字可信上限(32MB, 覆盖 16MB 对齐 + sliver)

    void unlinkLocked(free_block* Block) noexcept {
        if (Block->Prev) Block->Prev->Next = Block->Next;
        else Head = Block->Next;
        if (Block->Next) Block->Next->Prev = Block->Prev;
        Block->Prev = Block->Next = nullptr;
    }

    void insertSortedLocked(free_block* Block) noexcept {
        free_block* Prev = nullptr;
        free_block* Next = Head;
        while (Next && std::less<free_block*>{}(Next, Block)) { Prev = Next; Next = Next->Next; }
        Block->Prev = Prev;
        Block->Next = Next;
        if (Prev) Prev->Next = Block;
        else Head = Block;
        if (Next) Next->Prev = Block;
    }

    bool registerSegment(segment Seg) noexcept {
        auto* Node = static_cast<segment_node*>(allocateMetadata(sizeof(segment_node)));
        if (!Node) return false;
        Node->Seg = Seg;
        auto* Block = reinterpret_cast<free_block*>(Seg.Base);
        Block->Size = Seg.Size;
        Block->Prev = nullptr;
        Block->Seg = &Node->Seg;

        std::lock_guard Guard(Lock);
        Node->Next = Segments;
        Segments = Node;
        insertSortedLocked(Block);
        return true;
    }

    void unregisterSegmentLocked(segment* Seg) noexcept {
        segment_node** Link = &Segments;
        while (*Link) {
            if (&(*Link)->Seg == Seg) {
                segment_node* Dead = *Link;
                *Link = Dead->Next;
                freeMetadata(Dead);
                return;
            }
            Link = &(*Link)->Next;
        }
    }

    void destroyAll() noexcept {
        std::lock_guard Guard(Lock);
        segment_node* Node = Segments;
        while (Node) {
            segment_node* Next = Node->Next;
            Source.releaseSegment(Node->Seg);
            freeMetadata(Node);
            Node = Next;
        }
        Segments = nullptr;
        Head = nullptr;
    }

    SegmentSource  Source{};
    usize          ChunkHint;
    alignas(CacheLineSize) spin_lock Lock{};
    free_block*    Head{};
    segment_node*  Segments{};
};

} // namespace pebble::foundation::memory

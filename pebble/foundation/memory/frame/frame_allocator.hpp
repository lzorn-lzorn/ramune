//
// frame_allocator.hpp — 基于游戏帧的内存分配器(每线程双缓冲 bump)
//
// 定位(与旧 ScratchAllocator 相同思路, 但由"策略+来源"积木拼装):
//   * 每线程 TLS 双缓冲(A/B) bump, 热路径零锁零原子;
//   * slab 直接来自 segment_source(OS 页或静态缓冲), 完全不过 size class;
//   * 超过 bump 上限/来源耗尽 → 溢出到任意 allocator(通用堆), 打帧标签;
//   * beginFrame 只翻转缓冲并打帧号; reset() 是唯一回收入口 —— 二者解耦,
//     回收时机由驱动(通常按 GPU fence)决定;
//   * mark/release 嵌套 LIFO 回卷。
//
// 契约(违反即 UB): 线程亲和; 无逐块 free; 指针有效到下一次 reset()/
// release(mark); 不调用析构函数; reset() 前须确认 fence 完成。
//

#pragma once

#include <array>
#include <cstring>
#include <limits>

#include <foundation/type.hpp>

#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/strategy/bump_strategy.hpp>

namespace pebble::foundation::memory {

// 溢出块资源标签(供监控/跟踪按域统计)
inline constexpr u32 FrameOverflowTag = 0xFFFFFF00u;

template<segment_source Source, allocator Fallback, usize BufferCount = 2>
class frame_allocator {
    struct overflow_entry;  // 前向声明(frame_mark 引用) — 私有实现细节

public:
    using bump = bump_strategy<Source, true>;

    struct frame_mark {
        typename bump::bump_mark BumpMark{};
        overflow_entry*         OverflowHead{};
        usize                   Used{};
        u8                      Buffer{};
    };

    struct frame_stats {
        u32   Frame{};
        usize Used{};
        usize Peak{};
        usize OverflowCount{};
        usize OverflowBytes{};
        u8    Active{};
    };

    // 绑定溢出兜底与 slab 大小(须在任何线程首次分配前调用)
    static void bind(Fallback* Alloc, usize SlabBytes = 4 * 1024 * 1024) noexcept {
        GFallback = Alloc;
        GSlabBytes = SlabBytes;
    }

    static void setCurrentFrame(u32 Frame) noexcept { getTlsState().Frame = Frame; }
    [[nodiscard]] static u32 getCurrentFrame() noexcept { return getTlsState().Frame; }

    /** @brief 帧开始: 翻转活跃缓冲并打帧号(= swap + setFrame) */
    static void beginFrame(u32 Frame) noexcept {
        state& State = getTlsState();
        State.Active = static_cast<u8>(1 - State.Active);
        State.Frame = Frame;
    }

    [[nodiscard]] static void* allocate(usize Size, usize Align = 16, alloc_hints Hints = {}) {
        state& State = getTlsState();
        bump& Bump = State.Bumps[State.Active];
        if (void* Ptr = Bump.allocate(Size, Align, Hints)) [[likely]] {
            State.Used[State.Active] += Size;
            if (State.Used[State.Active] > State.Peak[State.Active]) State.Peak[State.Active] = State.Used[State.Active];
            return Ptr;
        }
        return allocateOverflow(State, Size, Align, Hints);
    }

    [[nodiscard]] static void* allocateZeroed(usize Size, usize Align = 16, alloc_hints Hints = {}) {
        void* Ptr = allocate(Size, Align, Hints);
        if (Ptr) std::memset(Ptr, 0, Size);
        return Ptr;
    }

    template<class Ty>
    [[nodiscard]] static Ty* allocateObject(alloc_hints Hints = {}) {
        return static_cast<Ty*>(allocate(sizeof(Ty), alignof(Ty), Hints));
    }

    template<class Ty>
    [[nodiscard]] static Ty* allocateArray(usize Count, alloc_hints Hints = {}) {
        if (Count > std::numeric_limits<usize>::max() / sizeof(Ty)) [[unlikely]] return nullptr;
        return static_cast<Ty*>(allocate(Count * sizeof(Ty), alignof(Ty), Hints));
    }

    [[nodiscard]] static frame_mark mark() noexcept {
        state& State = getTlsState();
        return frame_mark{State.Bumps[State.Active].mark(), State.OverflowHead[State.Active], State.Used[State.Active], State.Active};
    }

    static void release(frame_mark Mark) noexcept {
        state& State = getTlsState();
        // 释放 mark 之后的溢出块(链为栈序, 与 bump LIFO 一致)
        overflow_entry* Entry = State.OverflowHead[Mark.Buffer];
        while (Entry && Entry != Mark.OverflowHead) {
            overflow_entry* Next = Entry->Next;
            GFallback->deallocate(Entry->Ptr, Entry->Size, Entry->Align);
            State.OverflowCount[Mark.Buffer]--;
            State.OverflowBytes[Mark.Buffer] -= Entry->Size;
            Entry = Next;
        }
        State.OverflowHead[Mark.Buffer] = Mark.OverflowHead;
        State.Bumps[Mark.Buffer].release(Mark.BumpMark);
        State.Used[Mark.Buffer] = Mark.Used;
    }

    /** @brief 回收非活跃缓冲(契约: 其消费者/fence 已完成) */
    static void reset() noexcept {
        state& State = getTlsState();
        u8 const Inactive = static_cast<u8>((State.Active + 1) % BufferCount);
        overflow_entry* Entry = State.OverflowHead[Inactive];
        while (Entry) {
            overflow_entry* Next = Entry->Next;
            GFallback->deallocate(Entry->Ptr, Entry->Size, Entry->Align);
            Entry = Next;
        }
        State.OverflowHead[Inactive] = nullptr;
        State.Bumps[Inactive].reset();
        State.Used[Inactive] = State.Peak[Inactive] = 0;
        State.OverflowCount[Inactive] = State.OverflowBytes[Inactive] = 0;
    }

    /** @brief 线程退出: 归还本线程全部 slab/溢出 */
    static void onThreadExit() noexcept {
        state& State = getTlsState();
        for (usize Index = 0; Index < BufferCount; ++Index) {
            overflow_entry* Entry = State.OverflowHead[Index];
            while (Entry) {
                overflow_entry* Next = Entry->Next;
                GFallback->deallocate(Entry->Ptr, Entry->Size, Entry->Align);
                Entry = Next;
            }
            State.OverflowHead[Index] = nullptr;
            State.Bumps[Index].reset();
            State.Used[Index] = State.Peak[Index] = State.OverflowCount[Index] = State.OverflowBytes[Index] = 0;
        }
    }

    [[nodiscard]] static frame_stats stats() noexcept {
        state& State = getTlsState();
        return frame_stats{State.Frame, State.Used[State.Active], State.Peak[State.Active],
                     State.OverflowCount[State.Active], State.OverflowBytes[State.Active], State.Active};
    }

private:
    struct overflow_entry {
        void*           Ptr{};
        usize           Size{};
        usize           Align{};
        overflow_entry* Next{};
    };

    struct state {
        state() {
            usize const Slab = GSlabBytes != 0 ? GSlabBytes : 4 * 1024 * 1024;
            for (auto& Bump : Bumps) Bump.setChunkHint(Slab);
        }
        bump            Bumps[BufferCount];
        overflow_entry* OverflowHead[BufferCount]{};
        usize           Used[BufferCount]{};
        usize           Peak[BufferCount]{};
        usize           OverflowCount[BufferCount]{};
        usize           OverflowBytes[BufferCount]{};
        u8              Active{};
        u32             Frame{};
    };

    [[nodiscard]] static state& getTlsState() noexcept {
        thread_local state State;
        return State;
    }

    [[nodiscard]] static void* allocateOverflow(state& State, usize Size, usize Align, alloc_hints Hints) {
        if (!GFallback) return nullptr;
        // 溢出链条目从 bump 分配(不依赖兜底堆的布局)
        auto* Entry = static_cast<overflow_entry*>(
            State.Bumps[State.Active].allocate(sizeof(overflow_entry), alignof(overflow_entry)));
        if (!Entry) return nullptr;

        Hints.Lifetime = ELifetime::Transient;
        Hints.Tag = FrameOverflowTag;
        void* Ptr = GFallback->allocate(Size, Align, Hints);
        if (!Ptr) return nullptr;

        Entry->Ptr = Ptr;
        Entry->Size = Size;
        Entry->Align = Align;
        Entry->Next = State.OverflowHead[State.Active];
        State.OverflowHead[State.Active] = Entry;
        State.OverflowCount[State.Active]++;
        State.OverflowBytes[State.Active] += Size;
        State.Used[State.Active] += Size;
        if (State.Used[State.Active] > State.Peak[State.Active]) State.Peak[State.Active] = State.Used[State.Active];
        return Ptr;
    }

    inline static Fallback* GFallback{};
    inline static usize     GSlabBytes = 4 * 1024 * 1024;
};

} // namespace pebble::foundation::memory

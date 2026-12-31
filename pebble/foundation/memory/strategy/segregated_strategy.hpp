//
// segregated_strategy.hpp — size-class 中央堆(多线程中央池)
//
// 职责(与旧 CentralPool 对齐, 但结构大幅简化):
//   * span 头内嵌于 span 内存首部(不再有独立元数据池/预算);
//   * span 内存从 free_list_strategy(SpanStore)按页切出 —— 空闲 span 自动
//     合并、整段空闲自动归还来源, 复用"堆式策略"的全部回收逻辑;
//   * 页 → span 反查经无锁两级页表(2 次 acquire load), 释放路径不信任
//     调用方尺寸;
//   * 每 class × 8 分片, 各持自旋锁; 分片间可偷块(steal), 避免重复开 span。
//

#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <mutex>
#include <span>
#include <thread>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/size_classes.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/strategy/free_list_strategy.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::memory {

// 模板参数 SegmentSource(段来源类型)与成员 Source(来源实例)不同名:
// 同名成员在类作用域遮蔽模板参数([temp.local])。
template<segment_source SegmentSource>
class segregated_strategy {
public:
    static constexpr usize ShardCount          = 8;
    static constexpr usize RetainEmptySpanCount = 4;   // 每分片每类保留的空 span 数

    explicit segregated_strategy(usize SpanStoreChunkHint = 16 * 1024 * 1024)
        : SpanStore(SpanStoreChunkHint), PageMap(Source.granularity()) {}

    segregated_strategy(segregated_strategy const&)            = delete;
    segregated_strategy& operator=(segregated_strategy const&) = delete;

    // ---------------- alloc_strategy ----------------
    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const&) {
        if (Align > SmallAlign || Size == 0) [[unlikely]] return nullptr;
        u16 const ClassIndex = resolveClassIndex(Size);
        if (ClassIndex == InvalidClass) [[unlikely]] return nullptr;
        void* Block = nullptr;
        doFetchBatch(ClassIndex, std::span<void*>(&Block, 1), 1);
        return Block;
    }

    void deallocate(void* Ptr, usize, usize) noexcept {
        if (shard_key const Key = returnBlock(Ptr); Key.Class != InvalidClass) {
            trimEmptySpans(Key.Class, Key.Shard);
        }
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept {
        block_info const Info = probeBlock(Ptr);
        return Info.Valid ? Info.BlockSize : 0;
    }

    [[nodiscard]] bool isOwnerOf(void* Ptr) const noexcept {
        return probeBlock(Ptr).Valid;
    }

    // ---------------- central_pool(供 thread_cache) ----------------
    [[nodiscard]] u32 doFetchBatch(u16 ClassIndex, std::span<void*> Out, u32 Max) {
        u32 const MaxN = std::min<u32>(Max, static_cast<u32>(Out.size()));
        if (ClassIndex >= NumClasses || MaxN == 0) [[unlikely]] return 0;

        usize const Own = getThreadShard();

        // 1) 本分片 partial span
        if (u32 N = popFromShard(ClassIndex, Own, Out, MaxN)) return N;

        // 2) 跨分片偷块
        for (usize Index = 0; Index < ShardCount; ++Index) {
            if (Index == Own) continue;
            if (u32 N = popFromShard(ClassIndex, Index, Out, MaxN)) return N;
        }

        // 3) 复用空 span
        {
            shard& Shard = Buckets[ClassIndex][Own];
            std::lock_guard Guard(Shard.Lock);
            span* Span = Shard.Empty;
            if (Span) {
                Shard.Empty = Span->Next;
                if (Shard.Empty) Shard.Empty->Prev = nullptr;
                Shard.EmptyCount--;
                Span->Next = Span->Prev = nullptr;
                u32 const N = popBlocks(Span, Out, MaxN);
                Span->Prev = nullptr;
                Span->Next = Shard.Partial;
                if (Shard.Partial) Shard.Partial->Prev = Span;
                Shard.Partial = Span;
                return N;
            }
        }

        // 4) 新建 span
        span* Span = createSpan(ClassIndex, static_cast<u16>(Own));
        if (!Span) return 0;
        shard& Shard = Buckets[ClassIndex][Own];
        std::lock_guard Guard(Shard.Lock);
        linkSpan(Shard.Partial, Span);
        linkAll(Shard.All, Span);
        return popBlocks(Span, Out, MaxN);
    }

    void doReturnBatch(u16 ClassIndex, void* Head, u32 Count) noexcept {
        if (ClassIndex >= NumClasses || !Head) return;
        void* Block = Head;
        u32 Left = Count;
        while (Block && Left-- > 0) {
            void* Next = protectLink(Block, *reinterpret_cast<void**>(Block));
            if (shard_key const Key = returnBlock(Block); Key.Class != InvalidClass) {
                trimEmptySpans(Key.Class, Key.Shard);
            }
            Block = Next;
        }
    }

    [[nodiscard]] block_info probeBlock(void* Ptr) const noexcept {
        // 无锁反查 + 代次防 ABA: 字段读取前后各读一次 Gen, 失配即无效
        typename page_map::page_entry const PageEntry = PageMap.getPageEntry(Ptr);
        if (!PageEntry.Span) return {};
        span const* Span = PageEntry.Span;
        u32 const Gen = Span->Gen.load(std::memory_order_acquire);
        if (Span->Released.load(std::memory_order_acquire)) return {};

        u64 const Base = reinterpret_cast<u64>(Span);
        u64 const Addr = reinterpret_cast<u64>(Ptr);
        u64 const First = Base + Span->FirstBlockOffset;
        if (Addr < First) return {};
        u64 const Offset = Addr - First;
        if (Offset % Span->BlockSize != 0) return {};
        u32 const Index = static_cast<u32>(Offset / Span->BlockSize);
        if (Index >= Span->TotalBlocks) return {};

        if (Span->Gen.load(std::memory_order_acquire) != Gen) return {};  // 复用窗口
        return block_info{true, PageEntry.Class, Span->BlockSize,
                          reinterpret_cast<std::byte*>(First + usize(Index) * Span->BlockSize)};
    }

    [[nodiscard]] u32 getClassBlockSize(u16 ClassIndex) const noexcept {
        return ClassIndex < NumClasses ? static_cast<u32>(getClassSize(ClassIndex)) : 0;
    }

    // 预热: 每分片预建 span, 消除首分配冷启动
    usize prewarm(u16 ClassIndex, u32 SpansPerShard) {
        if (ClassIndex >= NumClasses || SpansPerShard == 0) return 0;
        usize Created = 0;
        for (usize Index = 0; Index < ShardCount; ++Index) {
            for (u32 J = 0; J < SpansPerShard; ++J) {
                span* Span = createSpan(ClassIndex, static_cast<u16>(Index));
                if (!Span) return Created;
                shard& Shard = Buckets[ClassIndex][Index];
                std::lock_guard Guard(Shard.Lock);
                linkSpan(Shard.Partial, Span);
                linkSpan(Shard.All, Span);
                ++Created;
            }
        }
        return Created;
    }

    // 整体回收(契约: quiescent, 无存活分配)
    void reset() noexcept {
        for (auto& Bucket : Buckets) {
            for (shard& Shard : Bucket) {
                std::lock_guard Guard(Shard.Lock);
                Shard.Partial = Shard.Empty = Shard.All = nullptr;
                Shard.EmptyCount = 0;
            }
        }
        PageMap.clear();
        SpanStore.reset();
    }

    // GC 辅助: 遍历全部在用块(活块 = 全块 - 空闲链)
    void walkLive(void (*Visitor)(void*, usize, void*), void* Context) {
        for (auto& Bucket : Buckets) {
            for (shard& Shard : Bucket) {
                std::lock_guard Guard(Shard.Lock);
                for (span* Span = Shard.All; Span; Span = Span->AllNext) {
                    if (Span->FreeCount == Span->TotalBlocks) continue;  // 全空闲
                    // 空闲块位图(GC 路径, 经 allocateMetadata 不触引擎堆)
                    usize const WordCount = (Span->TotalBlocks + 63) / 64;
                    auto* Bits = static_cast<u64*>(allocateMetadata(WordCount * 8));
                    if (!Bits) continue;
                    std::fill_n(Bits, WordCount, 0);
                    for (void* Block = Span->FreeHead; Block; Block = protectLink(Block, *reinterpret_cast<void**>(Block))) {
                        usize const Index = (reinterpret_cast<u64>(Block) -
                            (reinterpret_cast<u64>(Span) + Span->FirstBlockOffset)) / Span->BlockSize;
                        Bits[Index / 64] |= 1ull << (Index % 64);
                    }
                    u64 const First = reinterpret_cast<u64>(Span) + Span->FirstBlockOffset;
                    for (u32 Index = 0; Index < Span->TotalBlocks; ++Index) {
                        if ((Bits[Index / 64] & (1ull << (Index % 64))) == 0) {
                            Visitor(reinterpret_cast<void*>(First + usize(Index) * Span->BlockSize),
                                    Span->BlockSize, Context);
                        }
                    }
                    freeMetadata(Bits);
                }
            }
        }
    }

    [[nodiscard]] usize pageSize() const noexcept { return PageMap.pageSize(); }

private:
    // ---------------- span 头(内嵌于 span 首部, 无独立元数据池) ----------------
    // Gen 为复用代次(ABA 防护): 释放时自增, 复用继承+1 —— 持有旧指针的
    // 探测线程在任何阶段读到代次失配即判定无效, 不会把块还进"换了代"的 span。
    struct span {
        std::atomic<u32> Gen{0};
        std::atomic<bool>     Released{false};
        u16 ClassIndex = InvalidClass;
        u16 ShardIndex = 0;
        u32 BlockSize  = 0;
        u32 TotalBlocks = 0;
        u32 FreeCount  = 0;
        void*    FreeHead   = nullptr;
        u32 FirstBlockOffset = 0;
        u32 SpanBytes  = 0;
        span*    Next       = nullptr;   // partial/empty 桶链
        span*    Prev       = nullptr;
        span*    AllNext    = nullptr;   // 全 span 链(GC walk 用)
        span*    AllPrev    = nullptr;
    };

    struct alignas(CacheLineSize) shard {
        spin_lock Lock{};
        span*    Partial{};
        span*    Empty{};
        u32      EmptyCount{};
        span*    All{};
    };

    // ---------------- 无锁两级页表(页 → span* + 稳定 class/shard) ----------------
    // 条目携带 class/shard: 归还路径先按"稳定条目"锁分片, 再在锁内复核 span
    // 代次/释放位 —— span 头内嵌于 span 内存且会被复用, 只有锁内复核才安全。
    class page_map {
    public:
        struct page_entry {
            span*    Span{};
            u16 Class{};
            u16 Shard{};
            u32 Gen{};   // 注册时的 span 代次(释放/复用后必变)
        };

        explicit page_map(usize PageSize) : PageShift(std::bit_width(PageSize) - 1) {}

        void registerRange(std::byte* Base, usize Bytes, span* Span) noexcept {
            u64 const Start = reinterpret_cast<u64>(Base) >> PageShift;
            u64 const End = Start + (Bytes >> PageShift);
            for (u64 Page = Start; Page < End; ++Page) {
                if (entry* Entry = getEntry(Page, true)) {
                    Entry->Class = Span->ClassIndex;
                    Entry->Shard = Span->ShardIndex;
                    Entry->Gen = Span->Gen.load(std::memory_order_relaxed);
                    Entry->Span.store(Span, std::memory_order_release);
                }
            }
        }
        void unregisterRange(std::byte* Base, usize Bytes) noexcept {
            u64 const Start = reinterpret_cast<u64>(Base) >> PageShift;
            u64 const End = Start + (Bytes >> PageShift);
            for (u64 Page = Start; Page < End; ++Page) {
                if (entry* Entry = getEntry(Page, false)) {
                    Entry->Span.store(nullptr, std::memory_order_release);
                }
            }
        }
        [[nodiscard]] span* lookup(void const* Ptr) const noexcept {
            return getPageEntry(Ptr).Span;
        }
        [[nodiscard]] page_entry getPageEntry(void const* Ptr) const noexcept {
            page_entry Out{};
            u64 const Page = reinterpret_cast<u64>(Ptr) >> PageShift;
            if (entry const* Entry = getEntry(Page, false)) {
                Out.Span = Entry->Span.load(std::memory_order_acquire);
                if (Out.Span) {
                    Out.Class = Entry->Class;
                    Out.Shard = Entry->Shard;
                    Out.Gen = Entry->Gen;
                }
            }
            return Out;
        }
        void clear() noexcept {
            for (auto& Slot : L1) {
                chunk* Chunk = Slot.exchange(nullptr, std::memory_order_acq_rel);
                if (Chunk) freeMetadata(Chunk);
            }
        }
        [[nodiscard]] usize pageSize() const noexcept { return usize{1} << PageShift; }

    private:
        // 覆盖 2^18 × 2^18 = 2^36 页(4KB 页 = 256TB 虚拟地址, 覆盖 Windows
        // 用户态全量 VA); L1 固定 2MB(.bss), L2 chunk 4MB/个按 1GB 窗口惰性分配
        static constexpr usize L2Bits = 18;
        static constexpr usize L1Bits = 18;

        struct entry {
            std::atomic<span*> Span{nullptr};
            u16                Class{InvalidClass};
            u16                Shard{};
            u32                Gen{};
        };
        struct chunk { std::array<entry, 1 << L2Bits> Entries{}; };

        entry* getEntry(u64 Page, bool Create) const noexcept {
            usize const L1Index = Page >> L2Bits;
            if (L1Index >= L1.size()) [[unlikely]] return nullptr;
            chunk* Chunk = L1[L1Index].load(std::memory_order_acquire);
            if (!Chunk && Create) {
                void* Memory = allocateMetadata(sizeof(chunk));
                if (!Memory) return nullptr;
                Chunk = new (Memory) chunk();
                chunk* Expected = nullptr;
                if (!L1[L1Index].compare_exchange_strong(Expected, Chunk,
                        std::memory_order_acq_rel, std::memory_order_acquire)) {
                    freeMetadata(Chunk);   // 竞争失败方的冗余 chunk 直接回收
                    Chunk = Expected;
                }
            }
            if (!Chunk) return nullptr;
            return &Chunk->Entries[Page & ((usize{1} << L2Bits) - 1)];
        }

        // mutable: 查询路径(const)需惰性创建 L2 chunk
        mutable std::array<std::atomic<chunk*>, usize{1} << L1Bits> L1{};
        usize const PageShift;
    };

    // ---------------- 内部操作 ----------------
    [[nodiscard]] static usize getThreadShard() noexcept {
        thread_local usize const Hash =
            std::hash<std::thread::id>{}(std::this_thread::get_id());
        return Hash % ShardCount;
    }

    [[nodiscard]] static usize getSpanBytes(u32 BlockSize, usize PageSize) noexcept {
        usize Target = static_cast<usize>(BlockSize) * 64;
        if (Target < 64 * 1024) Target = 64 * 1024;
        if (Target > 2 * 1024 * 1024) Target = 2 * 1024 * 1024;
        return alignUp(Target, PageSize);
    }

    [[nodiscard]] span* createSpan(u16 ClassIndex, u16 Shard) {
        usize const Page = static_cast<usize>(PageMap.pageSize());
        u32 const BlockSize = static_cast<u32>(getClassSize(ClassIndex));
        usize const SpanBytes = getSpanBytes(BlockSize, Page);

        void* Memory = SpanStore.allocate(SpanBytes, Page, {});
        if (!Memory) return nullptr;

        // 复用代次继承: 若该内存曾承载旧 span(已释放), 新对象代次 = 旧 + 1,
        // 旧读者持有的代次立即失配(ABA 防护)
        u32 PrevGen = 0;
        std::memcpy(&PrevGen, Memory, sizeof(PrevGen));
        auto* Span = new (Memory) span();
        Span->Gen.store(PrevGen + 1, std::memory_order_relaxed);

        u32 const FirstOffset = static_cast<u32>(alignUp(sizeof(span), SmallAlign));
        u32 const TotalBlocks = static_cast<u32>((SpanBytes - FirstOffset) / BlockSize);

        Span->ClassIndex = ClassIndex;
        Span->ShardIndex = Shard;
        Span->BlockSize = BlockSize;
        Span->TotalBlocks = TotalBlocks;
        Span->FreeCount = TotalBlocks;
        Span->FirstBlockOffset = FirstOffset;
        Span->SpanBytes = static_cast<u32>(SpanBytes);

        // 构建侵入式空闲链(块首 8B 复用)
        auto* Base = static_cast<std::byte*>(Memory);
        void* Head = nullptr;
        for (u32 Index = 0; Index < TotalBlocks; ++Index) {
            void* Block = Base + FirstOffset + usize(Index) * BlockSize;
            *reinterpret_cast<void**>(Block) = protectLink(Block, Head);
            Head = Block;
        }
        Span->FreeHead = Head;

        // 注册页(先注册后发布: 块可被取走前映射必须就绪)
        PageMap.registerRange(Base, SpanBytes, Span);
        return Span;
    }

    static void linkSpan(span*& Head, span* Span) noexcept {
        Span->Prev = nullptr;
        Span->Next = Head;
        if (Head) Head->Prev = Span;
        Head = Span;
    }

    static void linkAll(span*& Head, span* Span) noexcept {
        Span->AllPrev = nullptr;
        Span->AllNext = Head;
        if (Head) Head->AllPrev = Span;
        Head = Span;
    }

    static void unlinkSpan(span*& Head, span* Span) noexcept {
        if (Span->Prev) Span->Prev->Next = Span->Next;
        else Head = Span->Next;
        if (Span->Next) Span->Next->Prev = Span->Prev;
        Span->Prev = Span->Next = nullptr;
    }

    static u32 popBlocks(span* Span, std::span<void*> Out, u32 MaxN) noexcept {
        u32 N = 0;
        while (N < MaxN && Span->FreeHead) {
            void* Block = Span->FreeHead;
            Span->FreeHead = protectLink(Block, *reinterpret_cast<void**>(Block));
            Out[N++] = Block;
        }
        Span->FreeCount -= N;
        return N;
    }

    u32 popFromShard(u16 ClassIndex, usize ShardIndex, std::span<void*> Out, u32 MaxN) {
        shard& Shard = Buckets[ClassIndex][ShardIndex];
        std::lock_guard Guard(Shard.Lock);
        span* Span = Shard.Partial;
        if (!Span) return 0;
        u32 const N = popBlocks(Span, Out, MaxN);
        if (Span->FreeCount == 0) {
            unlinkSpan(Shard.Partial, Span);  // full → 离开 partial 链(仍在 all 链)
        }
        return N;
    }

    // 归还单块(页表稳定条目锁分片 + 锁内复核 span 代次/释放位 + 状态机)
    // 返回 {Class, Shard} 供调用方裁剪; 未归还返回 Class == InvalidClass
    struct shard_key {
        u16 Class = InvalidClass;
        u16 Shard = 0;
    };
    [[nodiscard]] shard_key returnBlock(void* Block) noexcept;

    void trimEmptySpans(u16 ClassIndex, usize ShardIndex) noexcept {
        span* ReleasedSpans[8];
        for (;;) {
            usize N = 0;
            {
                shard& Shard = Buckets[ClassIndex][ShardIndex];
                std::lock_guard Guard(Shard.Lock);
                while (Shard.EmptyCount > RetainEmptySpanCount && N < 8) {
                    span* Span = Shard.Empty;
                    Shard.Empty = Span->Next;
                    if (Shard.Empty) Shard.Empty->Prev = nullptr;
                    Shard.EmptyCount--;
                    Span->Gen.fetch_add(1, std::memory_order_release);   // ABA: 旧读者立即失配
                    Span->Released.store(true, std::memory_order_release);
                    ReleasedSpans[N++] = Span;
                }
            }
            if (N == 0) return;
            for (usize Index = 0; Index < N; ++Index) releaseSpan(ReleasedSpans[Index]);
            if (N < 8) return;
        }
    }

    void releaseSpan(span* Span) noexcept {
        // 从 all 链摘除(其 home shard 锁下)
        shard& Shard = Buckets[Span->ClassIndex][Span->ShardIndex];
        {
            std::lock_guard Guard(Shard.Lock);
            if (Span->AllPrev) Span->AllPrev->AllNext = Span->AllNext;
            else Shard.All = Span->AllNext;
            if (Span->AllNext) Span->AllNext->AllPrev = Span->AllPrev;
            Span->AllPrev = Span->AllNext = nullptr;
        }
        PageMap.unregisterRange(reinterpret_cast<std::byte*>(Span), Span->SpanBytes);
        SpanStore.deallocate(Span, Span->SpanBytes, PageMap.pageSize());
    }

    SegmentSource Source{};
    free_list_strategy<SegmentSource, SmallAlign> SpanStore;
    page_map    PageMap;
    std::array<std::array<shard, ShardCount>, NumClasses> Buckets{};
};

// ---------------- 类外实现: 单块归还(锁内复核, 见类内注释) ----------------
template<segment_source SegmentSource>
typename segregated_strategy<SegmentSource>::shard_key
segregated_strategy<SegmentSource>::returnBlock(void* Block) noexcept {
    // 1) 稳定页表条目(条目随 span 注册/反注册, 但条目本身永不被释放)
    typename page_map::page_entry const PageEntry = PageMap.getPageEntry(Block);
    if (!PageEntry.Span || PageEntry.Class >= NumClasses) return {};

    // 2) 按条目携带的 class/shard 锁分片(不读取可能已释放的 span 字段)
    shard& Shard = Buckets[PageEntry.Class][PageEntry.Shard % ShardCount];
    std::lock_guard Guard(Shard.Lock);

    // 3) 锁内复核: 页表条目仍指向同一 span 且【代次一致】且未释放。
    //    代次比较(而非指针比较)防住"span 释放后同址复用"的 ABA 窗口;
    //    span 的摘链/释放位设置都在本 shard 锁下完成, 锁内复核通过后
    //    span 在临界区内必存活, 字段读写安全。
    typename page_map::page_entry const Now = PageMap.getPageEntry(Block);
    span* Span = Now.Span;
    if (Now.Span != PageEntry.Span || Now.Gen != PageEntry.Gen ||
        (Span && Span->Released.load(std::memory_order_acquire))) return {};

    // 4) 块位置校验(锁内安全)
    u64 const Addr  = reinterpret_cast<u64>(Block);
    u64 const Base  = reinterpret_cast<u64>(Span);
    u64 const First = Base + Span->FirstBlockOffset;
    if (Addr < First) return {};
    u64 const Offset = Addr - First;
    if (Offset % Span->BlockSize != 0) return {};
    if (Offset / Span->BlockSize >= Span->TotalBlocks) return {};

    // 5) 归还 + 状态机
    bool const WasFull = Span->FreeCount == 0;
    *reinterpret_cast<void**>(Block) = protectLink(Block, Span->FreeHead);
    Span->FreeHead = Block;
    Span->FreeCount++;

    if (WasFull) {
        linkSpan(Shard.Partial, Span);           // full → partial
    } else if (Span->FreeCount == Span->TotalBlocks) {
        unlinkSpan(Shard.Partial, Span);         // partial → empty
        Span->Prev = nullptr;
        Span->Next = Shard.Empty;
        if (Shard.Empty) Shard.Empty->Prev = Span;
        Shard.Empty = Span;
        Shard.EmptyCount++;
    }
    return {PageEntry.Class, static_cast<u16>(PageEntry.Shard % ShardCount)};
}

} // namespace pebble::foundation::memory

//
// handle_table.hpp — 句柄表(GC 重定位的基础组件)
//
// 句柄(32 位索引)→ 对象指针的间接层: 搬移式 GC 只需 setPtr 改写表项,
// 所有持有句柄的 gc_handle 自动看到新地址 —— 无需改写用户侧指针。
// 空闲句柄复用链内嵌于表槽(Ptr 低位标记), 分配/释放持自旋锁,
// get/setPtr 无锁原子。
//

#pragma once

#include <atomic>
#include <vector>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>

namespace pebble::foundation::memory {

class handle_table {
public:
    static constexpr u32 InvalidHandle = 0;

    handle_table() = default;
    handle_table(handle_table const&)            = delete;
    handle_table& operator=(handle_table const&) = delete;

    ~handle_table() {
        for (slot* Chunk : Chunks) freeMetadata(Chunk);
    }

    /** @brief 登记对象 → 新句柄(0 = 失败) */
    u32 acquire(void* Ptr, u16 TypeId) noexcept {
        std::lock_guard Guard(Lock);
        u32 Handle = takeFromFreeListLocked();
        if (!Handle) return 0;  // 扩容失败(OOM): getSlot(0) 会下标回绕越界, 必须拦截
        slot& Slot = getSlot(Handle);
        Slot.Ptr.store(Ptr, std::memory_order_release);
        Slot.TypeId.store(TypeId, std::memory_order_release);
        LiveCount++;
        return Handle;
    }

    [[nodiscard]] void* get(u32 Handle) const noexcept {
        if (!Handle) return nullptr;
        u64 const Ptr = reinterpret_cast<u64>(
            getSlot(Handle).Ptr.load(std::memory_order_acquire));
        return (Ptr & 1) ? nullptr : reinterpret_cast<void*>(Ptr);  // 低位 1 = 空闲槽
    }

    [[nodiscard]] u16 typeId(u32 Handle) const noexcept {
        if (!Handle) return 0;
        return getSlot(Handle).TypeId.load(std::memory_order_acquire);
    }

    /** @brief 搬移 GC 重定位: 更新句柄指向新地址 */
    void setPtr(u32 Handle, void* Ptr) noexcept {
        if (!Handle) return;
        getSlot(Handle).Ptr.store(Ptr, std::memory_order_release);
    }

    void release(u32 Handle) noexcept {
        if (!Handle) return;
        std::lock_guard Guard(Lock);
        slot& Slot = getSlot(Handle);
        if (reinterpret_cast<u64>(Slot.Ptr.load(std::memory_order_relaxed)) & 1) {
            return;  // 已释放
        }
        // 推入空闲链: Ptr 存 (下一空闲句柄 << 1) | 1
        Slot.Ptr.store(reinterpret_cast<void*>(static_cast<u64>((FreeHead << 1) | 1)),
                       std::memory_order_release);
        Slot.TypeId.store(0, std::memory_order_release);
        FreeHead = Handle;
        LiveCount--;
    }

    [[nodiscard]] usize liveCount() const noexcept { return LiveCount; }

private:
    struct slot {
        std::atomic<void*> Ptr{nullptr};
        std::atomic<u16>   TypeId{0};
    };
    static constexpr usize ChunkSlots = 256;

    [[nodiscard]] slot& getSlot(u32 Handle) noexcept {
        u32 const Index = Handle - 1;
        return Chunks[Index / ChunkSlots][Index % ChunkSlots];
    }
    [[nodiscard]] slot const& getSlot(u32 Handle) const noexcept {
        u32 const Index = Handle - 1;
        return Chunks[Index / ChunkSlots][Index % ChunkSlots];
    }

    u32 takeFromFreeListLocked() noexcept {
        if (!FreeHead) {
            // 扩容: 新 Chunk 全部句柄入空闲链
            void* Memory = allocateMetadata(sizeof(slot) * ChunkSlots);
            if (!Memory) return 0;
            auto* Slots = new (Memory) slot[ChunkSlots]();
            Chunks.push_back(Slots);
            u32 const Base = static_cast<u32>((Chunks.size() - 1) * ChunkSlots + 1);
            FreeHead = Base + ChunkSlots - 1;
            for (u32 Index = 0; Index < ChunkSlots; ++Index) {
                u32 const Handle = Base + Index;
                slot& Slot = Slots[Index];
                u32 const Next = (Index + 1 < ChunkSlots) ? Handle + 1 : 0;
                Slot.Ptr.store(reinterpret_cast<void*>(static_cast<u64>((Next << 1) | 1)),
                               std::memory_order_relaxed);
            }
        }
        u32 const Handle = FreeHead;
        u64 const Next = reinterpret_cast<u64>(
            getSlot(Handle).Ptr.load(std::memory_order_relaxed)) >> 1;
        FreeHead = static_cast<u32>(Next);
        return Handle;
    }

    alignas(CacheLineSize) spin_lock Lock{};
    std::vector<slot*>    Chunks{};  // 内部元数据: 由 std 管理, 与游戏堆无交集
    u32                   FreeHead{};
    usize                 LiveCount{};
};

} // namespace pebble::foundation::memory

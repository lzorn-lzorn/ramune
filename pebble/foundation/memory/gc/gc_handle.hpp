//
// gc_handle.hpp — 句柄式托管指针(重定位友好)
//
// 持有 32 位句柄而非裸地址: moving GC 经 handle_table::setPtr 搬移对象后,
// 本句柄解引用自动得到新地址。与旧 EncodedPtr(地址异或, 只防误用、不
// 支持搬移)不同, 句柄间接是复制式/压缩式 GC 的正确基座。
//

#pragma once

#include <foundation/type.hpp>

#include <foundation/memory/gc/handle_table.hpp>

namespace pebble::foundation::memory {

template<class Ty>
class gc_handle {
public:
    gc_handle() = default;
    gc_handle(handle_table* Table, u32 Index) noexcept : Table(Table), Index(Index) {}

    [[nodiscard]] Ty* get() const noexcept {
        return Table && Index ? static_cast<Ty*>(Table->get(Index)) : nullptr;
    }
    Ty* operator->() const noexcept { return get(); }
    Ty& operator*() const noexcept { return *get(); }
    [[nodiscard]] explicit operator bool() const noexcept { return get() != nullptr; }

    [[nodiscard]] u32 index() const noexcept { return Index; }
    [[nodiscard]] u16 typeId() const noexcept {
        return Table && Index ? Table->typeId(Index) : 0;
    }

    /** @brief 归还句柄(不析构对象; 对象内存由 GC 或 gcDelete 回收) */
    void release() noexcept {
        if (Table && Index) Table->release(Index);
        Table = nullptr;
        Index = 0;
    }

    /** @brief 丢弃句柄(所有权已转移) */
    void reset() noexcept { Table = nullptr; Index = 0; }

    /** @brief 搬移后重绑定(由 GC 调用) */
    void rebind(Ty* Ptr) noexcept {
        if (Table && Index) Table->setPtr(Index, Ptr);
    }

    /** @brief 登记现有 GC 对象 → 句柄 */
    [[nodiscard]] static gc_handle make(handle_table* Table, Ty* Object, u16 TypeId) noexcept {
        if (!Table || !Object) return {};
        u32 const Handle = Table->acquire(Object, TypeId);
        return Handle ? gc_handle{Table, Handle} : gc_handle{};
    }

private:
    handle_table* Table{};
    u32           Index{};
};

} // namespace pebble::foundation::memory

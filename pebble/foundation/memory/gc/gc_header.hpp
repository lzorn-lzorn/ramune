//
// gc_header.hpp — GC 托管对象的分配头 + gcNew/gcDelete 入口
//
// 布局 [pad][gc_header][Ty]: 头记录 {Magic, TypeId, Align, Size, Flags(mark/
// pinned), Generation}。任何满足 allocator 的分配器(通用堆/帧堆/自定义
// 策略)都可作为 GC 对象的承载 —— 标记位、代际、类型 id 齐备, 后续
// 标记-清扫或复制 GC 直接消费这些字段。
//

#pragma once

#include <utility>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>
#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/gc/type_descriptor.hpp>

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#   define NEWMEM_HAS_EXCEPTIONS 1
#else
#   define NEWMEM_HAS_EXCEPTIONS 0
#endif

namespace pebble::foundation::memory {

inline constexpr u32 GcHeaderMagic = 0x6A634F6Eu;  // "nOcj"

enum class EGcFlag : u8 {
    Marked = 1u << 0,   // 标记位(mark-sweep)
    Pinned = 1u << 1,   // 禁止搬移(copy GC)
};

struct gc_header {
    u32 Magic{GcHeaderMagic};
    u16 TypeId{};
    u16 Align{};
    u32 Size{};
    u8  Flags{};
    u8  Generation{};
};

// 头偏移(对齐感知, 保证对象满足 alignof(Ty))
template<class Ty>
constexpr usize getGcHeaderOffset() noexcept {
    return alignUp(sizeof(gc_header), alignof(Ty));
}
template<class Ty>
constexpr usize getGcTotalSize() noexcept {
    return getGcHeaderOffset<Ty>() + sizeof(Ty);
}

/** @brief 分配并构造 GC 托管对象(OOM 返回 nullptr, 构造异常自动回滚) */
// 形参/参数包不能与模板形参同名([temp.local] 禁止嵌套作用域重声明)。
template<class Ty, allocator Alloc, class... ArgTypes>
[[nodiscard]] Ty* gcNew(Alloc& Allocator, ArgTypes&&... Args) {
    constexpr usize Total = getGcTotalSize<Ty>();
    alloc_hints Hints{};
    Hints.Lifetime = ELifetime::GcManaged;
    void* Memory = Allocator.allocate(Total, alignof(Ty), Hints);
    if (!Memory) return nullptr;

    auto* Header = new (Memory) gc_header{};
    Header->Magic = GcHeaderMagic;
    Header->TypeId = typeIdOf<Ty>();
    Header->Align = static_cast<u16>(alignof(Ty));
    Header->Size = static_cast<u32>(sizeof(Ty));
    Header->Generation = 0;

    Ty* Object = reinterpret_cast<Ty*>(static_cast<std::byte*>(Memory) + getGcHeaderOffset<Ty>());
#if NEWMEM_HAS_EXCEPTIONS
    try {
        return new (Object) Ty(std::forward<ArgTypes>(Args)...);
    } catch (...) {
        Allocator.deallocate(Memory, Total, alignof(Ty));
        throw;
    }
#else
    return new (Object) Ty(std::forward<ArgTypes>(Args)...);
#endif
}

/** @brief 析构并释放 GC 托管对象 */
template<class Ty, allocator Alloc>
void gcDelete(Alloc& Allocator, Ty* Object) noexcept {
    if (!Object) return;
    auto* Header = reinterpret_cast<gc_header*>(
        reinterpret_cast<std::byte*>(Object) - getGcHeaderOffset<Ty>());
    if (Header->Magic != GcHeaderMagic) return;  // 非 GC 对象: 不处理
    Object->~Ty();
    Allocator.deallocate(Header, getGcTotalSize<Ty>(), alignof(Ty));
}

// ---- 标记位/代际访问器(GC 算法直接消费) ----
[[nodiscard]] inline bool isGcMarked(gc_header const* Header) noexcept {
    return Header && (Header->Flags & static_cast<u8>(EGcFlag::Marked)) != 0;
}
inline void setGcMark(gc_header* Header, bool Value) noexcept {
    if (!Header) return;
    if (Value) Header->Flags |= static_cast<u8>(EGcFlag::Marked);
    else Header->Flags &= ~static_cast<u8>(EGcFlag::Marked);
}

} // namespace pebble::foundation::memory

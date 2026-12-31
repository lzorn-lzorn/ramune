//
// new_delete.cpp — 全局 operator new/delete 覆盖(opt-in)
//
// 仅当 NEWMEM_ENABLE_GLOBAL_NEW=1 且本 TU 被链接时生效。
// sized delete → 带尺寸释放; 无尺寸 → deallocateUnknown(经归属反查)。
// 全部重载转发 pebble::foundation::memory::heap; 分配器内部元数据不经 operator new, 无自递归。
//

#include <new>
#include <cstdlib>

#include <foundation/type.hpp>
#include <foundation/memory/core/build.hpp>
#include <foundation/memory/facade/heap.hpp>

#if NEWMEM_ENABLE_GLOBAL_NEW

// ---------------------------------------------------------------------------
// 基础重载
// ---------------------------------------------------------------------------
void* operator new(usize Size) {
    if (void* Ptr = pebble::foundation::memory::heap::instance().tryAllocate(Size ? Size : 1)) return Ptr;
    pebble::foundation::memory::raiseBadAlloc();
}

void* operator new[](usize Size) {
    return ::operator new(Size);
}

void operator delete(void* Ptr) noexcept {
    pebble::foundation::memory::heap::instance().deallocate(Ptr, 0);
}

void operator delete[](void* Ptr) noexcept {
    ::operator delete(Ptr);
}

void operator delete(void* Ptr, usize Size) noexcept {
    pebble::foundation::memory::heap::instance().deallocate(Ptr, Size);
}

void operator delete[](void* Ptr, usize Size) noexcept {
    ::operator delete(Ptr, Size);
}

// ---------------------------------------------------------------------------
// nothrow 变体
// ---------------------------------------------------------------------------
void* operator new(usize Size, const std::nothrow_t&) noexcept {
    return pebble::foundation::memory::heap::instance().tryAllocate(Size ? Size : 1);
}

void* operator new[](usize Size, const std::nothrow_t&) noexcept {
    return pebble::foundation::memory::heap::instance().tryAllocate(Size ? Size : 1);
}

void operator delete(void* Ptr, const std::nothrow_t&) noexcept {
    ::operator delete(Ptr);
}

void operator delete[](void* Ptr, const std::nothrow_t&) noexcept {
    ::operator delete(Ptr);
}

// ---------------------------------------------------------------------------
// 对齐变体(C++17 align_val_t)
// ---------------------------------------------------------------------------
void* operator new(usize Size, std::align_val_t Align) {
    if (void* Ptr = pebble::foundation::memory::heap::instance().tryAllocate(Size ? Size : 1,
                                                                             static_cast<usize>(Align))) return Ptr;
    pebble::foundation::memory::raiseBadAlloc();
}

void* operator new[](usize Size, std::align_val_t Align) {
    return ::operator new(Size, Align);
}

void operator delete(void* Ptr, std::align_val_t Align) noexcept {
    pebble::foundation::memory::heap::instance().deallocate(Ptr, 0, static_cast<usize>(Align));
}

void operator delete[](void* Ptr, std::align_val_t Align) noexcept {
    ::operator delete(Ptr, Align);
}

void operator delete(void* Ptr, usize Size, std::align_val_t Align) noexcept {
    pebble::foundation::memory::heap::instance().deallocate(Ptr, Size, static_cast<usize>(Align));
}

void operator delete[](void* Ptr, usize Size, std::align_val_t Align) noexcept {
    ::operator delete(Ptr, Size, Align);
}

void* operator new(usize Size, std::align_val_t Align, const std::nothrow_t&) noexcept {
    return pebble::foundation::memory::heap::instance().tryAllocate(Size ? Size : 1, static_cast<usize>(Align));
}

void* operator new[](usize Size, std::align_val_t Align, const std::nothrow_t&) noexcept {
    return pebble::foundation::memory::heap::instance().tryAllocate(Size ? Size : 1, static_cast<usize>(Align));
}

void operator delete(void* Ptr, std::align_val_t Align, const std::nothrow_t&) noexcept {
    ::operator delete(Ptr, Align);
}

void operator delete[](void* Ptr, std::align_val_t Align, const std::nothrow_t&) noexcept {
    ::operator delete(Ptr, Align);
}

#endif

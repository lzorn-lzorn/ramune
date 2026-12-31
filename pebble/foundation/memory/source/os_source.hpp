//
// os_source.hpp — 系统页来源(OS 直连, 不经任何运行时分配器)
//
// acquireSegment 一次 reserve+commit(1 次 syscall), releaseSegment 整段归还。
// 这是"内存具体在哪里"的唯一 OS 落点; 一切策略都只见到 segment。
//

#pragma once

#include <foundation/type.hpp>

#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/basics.hpp>

#if defined(_WIN32)
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   include <Windows.h>
#else
#   include <sys/mman.h>
#   include <unistd.h>
#endif

namespace pebble::foundation::memory {

/**
 * @brief 系统页来源: 按页粒度 reserve+commit / release。
 *        直接调用 OS 原语, 全局 new 被替换后也无自递归。
 */
class os_source {
public:
    os_source() = default;

    [[nodiscard]] segment acquireSegment(usize MinBytes, usize Align) noexcept {
        usize const Page = pageSize();
        usize const Bytes = alignUp(MinBytes, Page);
        (void)Align;  // OS 页对齐天然满足任何 ≤ 页大小的对齐

#if defined(_WIN32)
        void* Ptr = VirtualAlloc(nullptr, Bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!Ptr) return {};
#else
        void* Ptr = ::mmap(nullptr, Bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (Ptr == MAP_FAILED) return {};
#endif
        return segment{static_cast<std::byte*>(Ptr), Bytes, nullptr};
    }

    void releaseSegment(segment Seg) noexcept {
        if (!Seg.isValid()) return;
#if defined(_WIN32)
        VirtualFree(Seg.Base, 0, MEM_RELEASE);
#else
        ::munmap(Seg.Base, Seg.Size);
#endif
    }

    [[nodiscard]] usize granularity() const noexcept { return pageSize(); }

    [[nodiscard]] static usize pageSize() noexcept {
#if defined(_WIN32)
        static usize const PageSize = [] {
            SYSTEM_INFO Info{};
            GetSystemInfo(&Info);
            return static_cast<usize>(Info.dwPageSize);
        }();
#else
        static usize const PageSize = static_cast<usize>(::sysconf(_SC_PAGESIZE));
#endif
        return PageSize;
    }
};

/**
 * @brief 系统堆来源: 直接 std::malloc/std::free 封装成段(整段=精确字节)。
 *        供"超大对象直通系统"与内部元数据兜底。
 */
class malloc_source {
public:
    [[nodiscard]] segment acquireSegment(usize MinBytes, usize Align) noexcept {
        (void)Align;
        void* Ptr = std::malloc(MinBytes ? MinBytes : 1);
        if (!Ptr) return {};
        return segment{static_cast<std::byte*>(Ptr), MinBytes, nullptr};
    }
    void releaseSegment(segment Seg) noexcept { std::free(Seg.Base); }
    [[nodiscard]] usize granularity() const noexcept { return alignof(std::max_align_t); }
};

} // namespace pebble::foundation::memory

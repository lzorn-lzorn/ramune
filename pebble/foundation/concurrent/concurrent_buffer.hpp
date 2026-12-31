#pragma once

#include <algorithm> // std::min
#include <array>     // double_buffer
#include <atomic>
#include <cstddef>
#include <cstring> // std::memset (double_buffer)
#include <memory>  // std::allocator_traits / std::addressof / std::unique_ptr
#include <optional>
#include <span>
#include <type_traits>
#include <utility> // std::move / std::forward / std::pair

#include <foundation/common.hpp> // CacheLineSize / isPowerOfTwo / LIKELY / exception 设施

namespace pebble::foundation {

enum class ERingBufferPolicy {
    SingleThread,
    SPSC,
    MPSC,
    MPMC,
};

template <typename T, typename AllocatorType, ERingBufferPolicy Policy>
class concurrent_buffer;

// ============================================================================
// 存储层: 只管裸存储的分配/释放与分配器的转移, 不关心元素生命周期.
// 四个策略共享这一层, 保证容量校验、bad_alloc 与移动语义的行为完全一致.
// ============================================================================
namespace concurrent_buffer_detail {

template <typename T, typename AllocatorType>
class buffer_storage {
protected:
    using allocator_type   = AllocatorType;
    using allocator_traits = std::allocator_traits<allocator_type>;
    using pointer          = typename allocator_traits::pointer;
    using size_type        = usize;

    static constexpr bool propagate_on_move = allocator_traits::propagate_on_container_move_assignment::value;

    // 移动构造/赋值能否不抛(与下方移动操作的 noexcept 条件一致; 派生类用它声明 noexcept,
    // 避免在 noexcept 说明符中直接求值基类构造/析构表达式触发访问检查问题).
    static constexpr bool is_nothrow_move_constructible() noexcept {
        return (propagate_on_move && std::is_nothrow_move_constructible_v<allocator_type>) ||
               allocator_traits::is_always_equal::value;
    }

    static constexpr bool is_nothrow_move_assignable() noexcept {
        return (propagate_on_move && std::is_nothrow_move_assignable_v<allocator_type>) ||
               allocator_traits::is_always_equal::value;
    }

    // 容量校验在任何内存分配之前执行(避免无效容量先分配后抛出的浪费与下标回绕).
    static size_type validateCapacity(size_type Capacity) {
        if (Capacity == 0 || !isPowerOfTwo(Capacity)) [[unlikely]] {
            raiseInvalidArgument("concurrent_buffer: capacity must be a power of two and > 0, got {}", Capacity);
        }
        return Capacity;
    }

    // 分配失败统一经 raiseBadAlloc 上报(无异常构建下走 GErrorObserver + abort).
    static pointer allocateBuffer(size_type Capacity, allocator_type& Alloc) {
        pointer Ptr = allocator_traits::allocate(Alloc, Capacity);
        if (Ptr == nullptr) [[unlikely]] {
            raiseBadAlloc("concurrent_buffer: failed to allocate storage for {} elements", Capacity);
        }
        return Ptr;
    }

    // 移动构造时的分配器转移:
    //  - 传播模式: 直接移动分配器;
    //  - 非传播模式: 要求分配器与默认构造实例相等, 否则抛出(此时 noexcept 条件必为 false).
    static allocator_type moveAllocator(allocator_type& SourceAlloc) {
        if constexpr (propagate_on_move) {
            return allocator_type(std::move(SourceAlloc));
        }
        else {
            if (!(allocator_type {} == SourceAlloc)) {
                raiseLogicError("concurrent_buffer: cannot move-construct with non-equal, non-propagating allocators");
            }
            return allocator_type {};
        }
    }

    buffer_storage(size_type InCapacity, const allocator_type& InAlloc)
        : Capacity(validateCapacity(InCapacity)), Mask(Capacity - 1), InnerBuffer(nullptr), Allocator(InAlloc) {
        InnerBuffer = allocateBuffer(Capacity, Allocator);
    }

    ~buffer_storage() {
        if (InnerBuffer != nullptr) {
            allocator_traits::deallocate(Allocator, InnerBuffer, Capacity);
        }
    }

    buffer_storage(const buffer_storage&)            = delete;
    buffer_storage& operator=(const buffer_storage&) = delete;

    buffer_storage(buffer_storage&& Other)
        noexcept((propagate_on_move && std::is_nothrow_move_constructible_v<allocator_type>) ||
                 allocator_traits::is_always_equal::value)
        : Capacity(Other.Capacity), Mask(Other.Mask), InnerBuffer(Other.InnerBuffer),
          Allocator(moveAllocator(Other.Allocator)) {
        // 抛出路径在 moveAllocator 中: 对象未构造完成, Other 仍保有原存储, 无泄漏/双释放.
        Other.Capacity    = 0;
        Other.Mask        = 0;
        Other.InnerBuffer = nullptr;
    }

    buffer_storage& operator=(buffer_storage&& Other)
        noexcept((propagate_on_move && std::is_nothrow_move_assignable_v<allocator_type>) ||
                 allocator_traits::is_always_equal::value) {
        if (this == &Other) {
            return *this;
        }

        if constexpr (propagate_on_move) {
            allocator_type NewAlloc(std::move(Other.Allocator)); // 可能抛出; 此时本对象状态尚未改动
            deallocate();
            Allocator   = std::move(NewAlloc);
            Capacity    = Other.Capacity;
            Mask        = Other.Mask;
            InnerBuffer = Other.InnerBuffer;
        }
        else {
            // 先校验再释放: 避免"已释放旧存储后抛异常"造成的悬垂指针/双释放.
            if (!(Allocator == Other.Allocator)) {
                raiseRuntimeError("concurrent_buffer: cannot move-assign with non-equal, non-propagating allocators");
            }
            deallocate();
            Capacity    = Other.Capacity;
            Mask        = Other.Mask;
            InnerBuffer = Other.InnerBuffer;
        }

        Other.Capacity    = 0;
        Other.Mask        = 0;
        Other.InnerBuffer = nullptr;
        return *this;
    }

    void deallocate() noexcept {
        if (InnerBuffer != nullptr) {
            allocator_traits::deallocate(Allocator, InnerBuffer, Capacity);
            InnerBuffer = nullptr;
        }
    }

    size_type      Capacity {0};
    size_type      Mask {0};
    pointer        InnerBuffer {nullptr};
    allocator_type Allocator {};
};

} // namespace concurrent_buffer_detail

// ============================================================================
// SingleThread — 无并发保护, 最快; 满/空直接抛异常(与 std::vector 一致的风格).
// 注意: 迭代器接口已移除 —— 并非所有策略都支持迭代器, 故不作为公开 API;
// 批量只读访问请使用 getLinearizeViews().
// ============================================================================
template <typename T, typename AllocatorType>
class concurrent_buffer<T, AllocatorType, ERingBufferPolicy::SingleThread>
    : private concurrent_buffer_detail::buffer_storage<T, AllocatorType> {
    using base = concurrent_buffer_detail::buffer_storage<T, AllocatorType>;

    // 依赖基类的成员须显式引入, 否则两阶段查找找不到
    using base::Allocator;
    using base::Capacity;
    using base::InnerBuffer;
    using base::Mask;

public:
    using value_type       = T;
    using allocator_type   = AllocatorType;
    using allocator_traits = std::allocator_traits<allocator_type>;
    using size_type        = usize;
    using difference_type  = typename allocator_traits::difference_type;
    using pointer          = typename allocator_traits::pointer;
    using const_pointer    = typename allocator_traits::const_pointer;
    using reference        = value_type &;
    using const_reference  = const value_type &;

    explicit concurrent_buffer(size_type InCapacity, const allocator_type& InAlloc = allocator_type {})
        : base(InCapacity, InAlloc) {
    }

    ~concurrent_buffer() {
        clear(); // 析构所有存活元素; base 析构随后释放存储
    }

    concurrent_buffer(const concurrent_buffer&)            = delete;
    concurrent_buffer& operator=(const concurrent_buffer&) = delete;

    concurrent_buffer(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_constructible())
        : base(std::move(Other)), Head(Other.Head), Tail(Other.Tail) {
        Other.Head = 0;
        Other.Tail = 0;
    }

    concurrent_buffer& operator=(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_assignable()) {
        if (this != &Other) {
            clear(); // 先析构自身元素: 即使分配器不兼容而抛出, 本对象仍为空且完好
            base::operator=(std::move(Other));
            Head = Other.Head;
            Tail = Other.Tail;
            Other.Head = 0;
            Other.Tail = 0;
        }
        return *this;
    }

    reference front() {
        if (isEmpty()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::front: buffer is empty");
        }
        return InnerBuffer[Head & Mask];
    }

    const_reference front() const {
        if (isEmpty()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::front: buffer is empty");
        }
        return InnerBuffer[Head & Mask];
    }

    reference back() {
        if (isEmpty()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::back: buffer is empty");
        }
        return InnerBuffer[(Tail - 1) & Mask];
    }

    const_reference back() const {
        if (isEmpty()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::back: buffer is empty");
        }
        return InnerBuffer[(Tail - 1) & Mask];
    }

    void pushBack(const value_type& Value) {
        if (isFull()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::pushBack: buffer is full (capacity = {})", Capacity);
        }
        const size_type Idx = Tail & Mask;
        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[Idx]), Value);
        ++Tail;
    }

    void pushBack(value_type&& Value) {
        if (isFull()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::pushBack: buffer is full (capacity = {})", Capacity);
        }
        const size_type Idx = Tail & Mask;
        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[Idx]), std::move(Value));
        ++Tail;
    }

    template <typename... Args>
    T& emplaceBack(Args&&... InArgs) {
        if (isFull()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::emplaceBack: buffer is full (capacity = {})", Capacity);
        }
        const size_type Idx = Tail & Mask;
        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[Idx]), std::forward<Args>(InArgs)...);
        ++Tail;
        return InnerBuffer[Idx];
    }

    void pop_front() {
        if (isEmpty()) [[unlikely]] {
            raiseOutOfRange("concurrent_buffer::pop_front: buffer is empty");
        }
        const size_type Idx = Head & Mask;
        if constexpr (!std::is_trivially_destructible_v<value_type>) {
            allocator_traits::destroy(Allocator, std::addressof(InnerBuffer[Idx]));
        }
        ++Head;
    }

    void clear() noexcept {
        if constexpr (std::is_trivially_destructible_v<value_type>) {
            Head = Tail; // 平凡析构: 无需逐元素析构
        }
        else {
            while (!isEmpty()) {
                const size_type Idx = Head & Mask;
                allocator_traits::destroy(Allocator, std::addressof(InnerBuffer[Idx]));
                ++Head;
            }
        }
    }

    [[nodiscard]] bool isEmpty() const noexcept {
        return Head == Tail;
    }

    [[nodiscard]] bool isFull() const noexcept {
        return getSize() == Capacity;
    }

    [[nodiscard]] size_type getSize() const noexcept {
        return Tail - Head;
    }

    [[nodiscard]] size_type getCapacity() const noexcept {
        return Capacity;
    }

    [[nodiscard]] size_type getMaxSize() const noexcept {
        return allocator_traits::max_size(Allocator);
    }

    /// 将环形数据转为两个连续 span(无拷贝). 调用期间禁止修改缓冲区.
    [[nodiscard]] std::pair<std::span<T>, std::span<T>> getLinearizeViews() noexcept {
        const size_type TmpSize = getSize();
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = Head & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] std::pair<std::span<const T>, std::span<const T>> getLinearizeViews() const noexcept {
        const size_type TmpSize = getSize();
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = Head & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<const T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<const T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] allocator_type getAllocator() const noexcept {
        return Allocator;
    }

private:
    size_type Head {0};
    size_type Tail {0};
};

// ============================================================================
// SPSC — 单生产者单消费者, 无锁. tryPush 失败 = 队满(原值完好),
// tryPop 返回 nullopt = 队空.
// ============================================================================
template <typename T, typename AllocatorType>
class concurrent_buffer<T, AllocatorType, ERingBufferPolicy::SPSC>
    : private concurrent_buffer_detail::buffer_storage<T, AllocatorType> {
    using base = concurrent_buffer_detail::buffer_storage<T, AllocatorType>;

    // 依赖基类的成员须显式引入, 否则两阶段查找找不到
    using base::Allocator;
    using base::Capacity;
    using base::InnerBuffer;
    using base::Mask;

public:
    using value_type       = T;
    using allocator_type   = AllocatorType;
    using allocator_traits = std::allocator_traits<allocator_type>;
    using size_type        = usize;
    using difference_type  = typename allocator_traits::difference_type;
    using pointer          = typename allocator_traits::pointer;
    using const_pointer    = typename allocator_traits::const_pointer;
    using reference        = value_type &;
    using const_reference  = const value_type &;

    explicit concurrent_buffer(size_type InCapacity, const allocator_type& InAlloc = allocator_type {})
        : base(InCapacity, InAlloc) {
    }

    ~concurrent_buffer() {
        clear(); // 前提: 所有生产者已停止(与 clear 相同的契约)
    }

    concurrent_buffer(const concurrent_buffer&)            = delete;
    concurrent_buffer& operator=(const concurrent_buffer&) = delete;

    concurrent_buffer(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_constructible())
        : base(std::move(Other)) {
        Head.store(Other.Head.load(std::memory_order_relaxed), std::memory_order_relaxed);
        Tail.store(Other.Tail.load(std::memory_order_relaxed), std::memory_order_relaxed);
        Other.Head.store(0, std::memory_order_relaxed);
        Other.Tail.store(0, std::memory_order_relaxed);
    }

    concurrent_buffer& operator=(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_assignable()) {
        if (this != &Other) {
            clear();
            base::operator=(std::move(Other));
            Head.store(Other.Head.load(std::memory_order_relaxed), std::memory_order_relaxed);
            Tail.store(Other.Tail.load(std::memory_order_relaxed), std::memory_order_relaxed);
            Other.Head.store(0, std::memory_order_relaxed);
            Other.Tail.store(0, std::memory_order_relaxed);
        }
        return *this;
    }

    bool tryPush(const value_type& Value)
        noexcept(std::is_nothrow_copy_constructible_v<value_type>) {
        const size_type TmpHead = Head.load(std::memory_order_acquire);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);

        if ((TmpTail - TmpHead) >= Capacity) [[unlikely]] {
            return false;
        }

        const size_type Idx = TmpTail & Mask;
        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[Idx]), Value);
        Tail.store(TmpTail + 1, std::memory_order_release);
        return true;
    }

    bool tryPush(value_type&& Value)
        noexcept(std::is_nothrow_move_constructible_v<value_type>) {
        const size_type TmpHead = Head.load(std::memory_order_acquire);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);

        if ((TmpTail - TmpHead) >= Capacity) [[unlikely]] {
            return false;
        }

        const size_type Idx = TmpTail & Mask;
        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[Idx]), std::move(Value));
        Tail.store(TmpTail + 1, std::memory_order_release);
        return true;
    }

    template <typename... Args>
    bool tryEmplace(Args&&... InArgs)
        noexcept(std::is_nothrow_constructible_v<value_type, Args &&...>) {
        const size_type TmpHead = Head.load(std::memory_order_acquire);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);

        if ((TmpTail - TmpHead) >= Capacity) [[unlikely]] {
            return false;
        }

        const size_type Idx = TmpTail & Mask;
        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[Idx]), std::forward<Args>(InArgs)...);
        Tail.store(TmpTail + 1, std::memory_order_release);
        return true;
    }

    std::optional<value_type> tryPop()
        noexcept(std::is_nothrow_move_constructible_v<value_type>) {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_acquire);
        if (TmpHead == TmpTail) [[unlikely]] {
            return std::nullopt;
        }

        const size_type Idx = TmpHead & Mask;
        std::optional<value_type> Ret(std::in_place, std::move(InnerBuffer[Idx]));
        allocator_traits::destroy(Allocator, std::addressof(InnerBuffer[Idx]));
        Head.store(TmpHead + 1, std::memory_order_release);
        return Ret;
    }

    void clear() noexcept {
        // 前提: 所有生产者已停止
        if constexpr (std::is_trivially_destructible_v<value_type>) {
            Head.store(Tail.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
        else {
            while (auto Val = tryPop()) {
                (void) Val;
            }
        }
    }

    // ---- 容量查询(仅快照, 值瞬时失效) ----
    [[nodiscard]] bool isEmpty() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        return TmpHead == TmpTail;
    }

    [[nodiscard]] bool isFull() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        return TmpTail - TmpHead == Capacity;
    }

    [[nodiscard]] size_type getSize() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        return TmpTail - TmpHead;
    }

    [[nodiscard]] size_type getCapacity() const noexcept {
        return Capacity;
    }

    [[nodiscard]] size_type getMaxSize() const noexcept {
        return allocator_traits::max_size(Allocator);
    }

    /// 线性化视图. 仅当生产者与消费者线程均已停止时安全.
    [[nodiscard]] std::pair<std::span<T>, std::span<T>> getLinearizeViews() noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        const size_type TmpSize = TmpTail - TmpHead;
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = TmpHead & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] std::pair<std::span<const T>, std::span<const T>> getLinearizeViews() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        const size_type TmpSize = TmpTail - TmpHead;
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = TmpHead & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<const T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<const T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] allocator_type getAllocator() const noexcept {
        return Allocator;
    }

private:
    alignas(CacheLineSize) std::atomic<size_type> Head {0};
    alignas(CacheLineSize) std::atomic<size_type> Tail {0};
};

// ============================================================================
// MPSC — 多生产者单消费者.
//   - 生产者以 CAS 认领 Tail 槽位, 构造完成后置 Ready 标志发布;
//   - 单消费者按 Ready 标志确认发布, 无需 CAS.
//   - 元素类型要求: nothrow move constructible(认领槽位后必须完成发布).
//   - 槽位状态数组经 rebind 走外部内存分配器(不绕行全局 new).
// ============================================================================
template <typename T, typename AllocatorType>
class concurrent_buffer<T, AllocatorType, ERingBufferPolicy::MPSC>
    : private concurrent_buffer_detail::buffer_storage<T, AllocatorType> {
    using base = concurrent_buffer_detail::buffer_storage<T, AllocatorType>;

    // 依赖基类的成员须显式引入, 否则两阶段查找找不到
    using base::Allocator;
    using base::Capacity;
    using base::InnerBuffer;
    using base::Mask;

    // 槽位就绪标志: 0 = 空闲, 1 = 已发布
    using slot_flag        = std::atomic<unsigned char>;
    using slot_flag_alloc  = typename std::allocator_traits<AllocatorType>::template rebind_alloc<slot_flag>;
    using slot_flag_traits = std::allocator_traits<slot_flag_alloc>;

    struct slot_flag_deleter {
        slot_flag_alloc Alloc {};
        usize           Count {0};

        void operator()(slot_flag* Ptr) noexcept {
            slot_flag_traits::deallocate(Alloc, Ptr, Count);
        }
    };

    using slot_flags_holder = std::unique_ptr<slot_flag[], slot_flag_deleter>;

    static slot_flags_holder allocateSlotFlags(usize Capacity, const AllocatorType& Alloc) {
        slot_flag_alloc FlagAlloc(Alloc);
        slot_flag* Ptr = slot_flag_traits::allocate(FlagAlloc, Capacity);
        if (Ptr == nullptr) [[unlikely]] {
            raiseBadAlloc("concurrent_buffer: failed to allocate slot-state array ({} slots)", Capacity);
        }

        slot_flags_holder Result(Ptr, slot_flag_deleter {FlagAlloc, Capacity});
        for (usize I = 0; I < Capacity; ++I) {
            slot_flag_traits::construct(FlagAlloc, std::addressof(Ptr[I]), static_cast<unsigned char>(0));
        }
        return Result;
    }

    // 认领队尾槽位; 队满返回 nullopt
    [[nodiscard]] std::optional<usize> claimSlot() noexcept {
        usize TmpTail;
        do {
            const usize TmpHead = Head.load(std::memory_order_acquire);
            TmpTail             = Tail.load(std::memory_order_relaxed);
            if ((TmpTail - TmpHead) >= Capacity) [[unlikely]] {
                return std::nullopt;
            }
        }
        while (!Tail.compare_exchange_weak(TmpTail,
                                           TmpTail + 1,
                                           std::memory_order_acq_rel,
                                           std::memory_order_relaxed));
        return TmpTail & Mask;
    }

    void publishSlot(usize Idx) noexcept {
        Ready[Idx].store(1, std::memory_order_release);
    }

public:
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "concurrent_buffer<MPSC>: value_type must be nothrow move constructible "
                  "(a claimed slot must be published; a throwing move would deadlock the ring)");

    using value_type       = T;
    using allocator_type   = AllocatorType;
    using allocator_traits = std::allocator_traits<allocator_type>;
    using size_type        = usize;
    using difference_type  = typename allocator_traits::difference_type;
    using pointer          = typename allocator_traits::pointer;
    using const_pointer    = typename allocator_traits::const_pointer;
    using reference        = value_type &;
    using const_reference  = const value_type &;

    explicit concurrent_buffer(size_type InCapacity, const allocator_type& InAlloc = allocator_type {})
        : base(InCapacity, InAlloc), Ready(allocateSlotFlags(Capacity, Allocator)) {
    }

    ~concurrent_buffer() {
        clear(); // 前提: 所有生产者已停止
    }

    concurrent_buffer(const concurrent_buffer&)            = delete;
    concurrent_buffer& operator=(const concurrent_buffer&) = delete;

    concurrent_buffer(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_constructible() && std::is_nothrow_move_constructible_v<slot_flags_holder>)
        : base(std::move(Other)), Ready(std::move(Other.Ready)) {
        Head.store(Other.Head.load(std::memory_order_relaxed), std::memory_order_relaxed);
        Tail.store(Other.Tail.load(std::memory_order_relaxed), std::memory_order_relaxed);
        Other.Head.store(0, std::memory_order_relaxed);
        Other.Tail.store(0, std::memory_order_relaxed);
    }

    concurrent_buffer& operator=(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_assignable() && std::is_nothrow_move_assignable_v<slot_flags_holder>) {
        if (this != &Other) {
            clear();
            base::operator=(std::move(Other));
            Ready = std::move(Other.Ready);
            Head.store(Other.Head.load(std::memory_order_relaxed), std::memory_order_relaxed);
            Tail.store(Other.Tail.load(std::memory_order_relaxed), std::memory_order_relaxed);
            Other.Head.store(0, std::memory_order_relaxed);
            Other.Tail.store(0, std::memory_order_relaxed);
        }
        return *this;
    }

    bool tryPush(value_type&& Value) noexcept {
        const auto Claimed = claimSlot();
        if (!Claimed) [[unlikely]] {
            return false;
        }

        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[*Claimed]), std::move(Value));
        publishSlot(*Claimed);
        return true;
    }

    bool tryPush(const value_type& Value)
        noexcept(std::is_nothrow_copy_constructible_v<value_type>) {
        if constexpr (std::is_nothrow_copy_constructible_v<value_type>) {
            const auto Claimed = claimSlot();
            if (!Claimed) [[unlikely]] {
                return false;
            }

            allocator_traits::construct(Allocator, std::addressof(InnerBuffer[*Claimed]), Value);
            publishSlot(*Claimed);
            return true;
        }
        else {
            value_type Tmp(Value);          // 拷贝可能抛出: 尚未认领槽位, 缓冲区保持一致
            return tryPush(std::move(Tmp)); // 移动为 nothrow(类级 static_assert 保证)
        }
    }

    template <typename... Args>
    bool tryEmplace(Args&&... InArgs)
        noexcept(std::is_nothrow_constructible_v<value_type, Args &&...>) {
        if constexpr (std::is_nothrow_constructible_v<value_type, Args&&...>) {
            const auto Claimed = claimSlot();
            if (!Claimed) [[unlikely]] {
                return false;
            }

            allocator_traits::construct(Allocator,
                                        std::addressof(InnerBuffer[*Claimed]),
                                        std::forward<Args>(InArgs)...);
            publishSlot(*Claimed);
            return true;
        }
        else {
            value_type Tmp(std::forward<Args>(InArgs)...); // 构造可能抛出: 尚未认领槽位
            return tryPush(std::move(Tmp));
        }
    }

    std::optional<value_type> tryPop() noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type Idx     = TmpHead & Mask;

        if (Ready[Idx].load(std::memory_order_acquire) == 0) [[unlikely]] {
            return std::nullopt;
        }

        std::optional<value_type> Ret(std::in_place, std::move(InnerBuffer[Idx]));
        allocator_traits::destroy(Allocator, std::addressof(InnerBuffer[Idx]));
        Ready[Idx].store(0, std::memory_order_relaxed);
        Head.store(TmpHead + 1, std::memory_order_release);
        return Ret;
    }

    void clear() noexcept {
        // 前提: 调用 clear 前所有生产者已停止, 否则可能漏删正在构造的元素
        if constexpr (std::is_trivially_destructible_v<value_type>) {
            Head.store(Tail.load(std::memory_order_relaxed), std::memory_order_relaxed);
            for (size_type I = 0; I < Capacity; ++I) {
                Ready[I].store(0, std::memory_order_relaxed); // 清零就绪标志, 防止幽灵弹出
            }
        }
        else {
            while (auto Val = tryPop()) {
                (void) Val;
            }
        }
    }

    [[nodiscard]] bool isEmpty() const noexcept {
        return Head.load(std::memory_order_relaxed) == Tail.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool isFull() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        return TmpTail - TmpHead == Capacity;
    }

    [[nodiscard]] size_type getSize() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        return TmpTail - TmpHead;
    }

    [[nodiscard]] size_type getCapacity() const noexcept {
        return Capacity;
    }

    [[nodiscard]] size_type getMaxSize() const noexcept {
        return allocator_traits::max_size(Allocator);
    }

    /// 线性化视图. 仅当所有线程均已停止时安全.
    [[nodiscard]] std::pair<std::span<T>, std::span<T>> getLinearizeViews() noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        const size_type TmpSize = TmpTail - TmpHead;
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = TmpHead & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] std::pair<std::span<const T>, std::span<const T>> getLinearizeViews() const noexcept {
        const size_type TmpHead = Head.load(std::memory_order_relaxed);
        const size_type TmpTail = Tail.load(std::memory_order_relaxed);
        const size_type TmpSize = TmpTail - TmpHead;
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = TmpHead & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<const T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<const T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] allocator_type getAllocator() const noexcept {
        return Allocator;
    }

private:
    alignas(CacheLineSize) std::atomic<size_type> Head {0};
    alignas(CacheLineSize) std::atomic<size_type> Tail {0};

    // 每个槽位的就绪标志(经外部分配器分配)
    slot_flags_holder Ready;
};

// ============================================================================
// MPMC — Vyukov 序列号环形队列. 多生产者多消费者.
//   - 槽位状态数组经 rebind 走外部内存分配器(不绕行全局 new).
//   - 元素类型要求: nothrow move constructible(同上, 认领后必须发布).
// ============================================================================
template <typename T, typename AllocatorType>
class concurrent_buffer<T, AllocatorType, ERingBufferPolicy::MPMC>
    : private concurrent_buffer_detail::buffer_storage<T, AllocatorType> {
    using base = concurrent_buffer_detail::buffer_storage<T, AllocatorType>;

    // 依赖基类的成员须显式引入, 否则两阶段查找找不到
    using base::Allocator;
    using base::Capacity;
    using base::InnerBuffer;
    using base::Mask;

    // 槽位状态序列号: 期望写入序列号 == Pos 时槽位空闲; == Pos + 1 时已发布可消费.
    using slot_seq        = std::atomic<usize>;
    using slot_seq_alloc  = typename std::allocator_traits<AllocatorType>::template rebind_alloc<slot_seq>;
    using slot_seq_traits = std::allocator_traits<slot_seq_alloc>;

    struct slot_seq_deleter {
        slot_seq_alloc Alloc {};
        usize          Count {0};

        void operator()(slot_seq* Ptr) noexcept {
            slot_seq_traits::deallocate(Alloc, Ptr, Count);
        }
    };

    using slot_seqs_holder = std::unique_ptr<slot_seq[], slot_seq_deleter>;

    static slot_seqs_holder allocateSlotSeqs(usize Capacity, const AllocatorType& Alloc) {
        slot_seq_alloc SeqAlloc(Alloc);
        slot_seq* Ptr = slot_seq_traits::allocate(SeqAlloc, Capacity);
        if (Ptr == nullptr) [[unlikely]] {
            raiseBadAlloc("concurrent_buffer: failed to allocate slot-sequence array ({} slots)", Capacity);
        }

        slot_seqs_holder Result(Ptr, slot_seq_deleter {SeqAlloc, Capacity});
        // 槽位 i 期望的写入序列号初始化为 i
        for (usize I = 0; I < Capacity; ++I) {
            slot_seq_traits::construct(SeqAlloc, std::addressof(Ptr[I]), I);
        }
        return Result;
    }

    // 认领写入位置; 槽位忙(满)返回 nullopt
    [[nodiscard]] std::optional<usize> claimEnqueue() noexcept {
        usize Pos = EnqueuePos.load(std::memory_order_relaxed);
        while (true) {
            const usize Idx = Pos & Mask;
            const usize Seq = Sequence[Idx].load(std::memory_order_acquire);
            if (Seq != Pos) [[unlikely]] {
                return std::nullopt;
            }
            if (EnqueuePos.compare_exchange_weak(Pos,
                                                 Pos + 1,
                                                 std::memory_order_relaxed,
                                                 std::memory_order_relaxed)) {
                return Pos;
            }
            // CAS 失败: Pos 已更新为最新值, 重试
        }
    }

    void publishEnqueue(usize Pos) noexcept {
        Sequence[Pos & Mask].store(Pos + 1, std::memory_order_release);
    }

public:
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "concurrent_buffer<MPMC>: value_type must be nothrow move constructible "
                  "(a claimed slot must be published; a throwing move would deadlock the ring)");

    using value_type       = T;
    using allocator_type   = AllocatorType;
    using allocator_traits = std::allocator_traits<allocator_type>;
    using size_type        = usize;
    using difference_type  = typename allocator_traits::difference_type;
    using pointer          = typename allocator_traits::pointer;
    using const_pointer    = typename allocator_traits::const_pointer;
    using reference        = value_type &;
    using const_reference  = const value_type &;

    explicit concurrent_buffer(size_type InCapacity, const allocator_type& InAlloc = allocator_type {})
        : base(InCapacity, InAlloc), Sequence(allocateSlotSeqs(Capacity, Allocator)) {
    }

    ~concurrent_buffer() {
        clear(); // 前提: 所有生产者/消费者已停止
    }

    concurrent_buffer(const concurrent_buffer&)            = delete;
    concurrent_buffer& operator=(const concurrent_buffer&) = delete;

    concurrent_buffer(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_constructible() && std::is_nothrow_move_constructible_v<slot_seqs_holder>)
        : base(std::move(Other)), Sequence(std::move(Other.Sequence)) {
        EnqueuePos.store(Other.EnqueuePos.load(std::memory_order_relaxed), std::memory_order_relaxed);
        DequeuePos.store(Other.DequeuePos.load(std::memory_order_relaxed), std::memory_order_relaxed);
        Other.EnqueuePos.store(0, std::memory_order_relaxed);
        Other.DequeuePos.store(0, std::memory_order_relaxed);
    }

    concurrent_buffer& operator=(concurrent_buffer&& Other)
        noexcept(base::is_nothrow_move_assignable() && std::is_nothrow_move_assignable_v<slot_seqs_holder>) {
        if (this != &Other) {
            clear();
            base::operator=(std::move(Other));
            Sequence = std::move(Other.Sequence);
            EnqueuePos.store(Other.EnqueuePos.load(std::memory_order_relaxed), std::memory_order_relaxed);
            DequeuePos.store(Other.DequeuePos.load(std::memory_order_relaxed), std::memory_order_relaxed);
            Other.EnqueuePos.store(0, std::memory_order_relaxed);
            Other.DequeuePos.store(0, std::memory_order_relaxed);
        }
        return *this;
    }

    bool tryPush(value_type&& Value) noexcept {
        const auto Pos = claimEnqueue();
        if (!Pos) [[unlikely]] {
            return false;
        }

        allocator_traits::construct(Allocator, std::addressof(InnerBuffer[*Pos & Mask]), std::move(Value));
        publishEnqueue(*Pos);
        return true;
    }

    bool tryPush(const value_type& Value)
        noexcept(std::is_nothrow_copy_constructible_v<value_type>) {
        if constexpr (std::is_nothrow_copy_constructible_v<value_type>) {
            const auto Pos = claimEnqueue();
            if (!Pos) [[unlikely]] {
                return false;
            }

            allocator_traits::construct(Allocator, std::addressof(InnerBuffer[*Pos & Mask]), Value);
            publishEnqueue(*Pos);
            return true;
        }
        else {
            value_type Tmp(Value);          // 拷贝可能抛出: 尚未认领槽位, 缓冲区保持一致
            return tryPush(std::move(Tmp)); // 移动为 nothrow(类级 static_assert 保证)
        }
    }

    template <typename... Args>
    bool tryEmplace(Args&&... InArgs)
        noexcept(std::is_nothrow_constructible_v<value_type, Args &&...>) {
        if constexpr (std::is_nothrow_constructible_v<value_type, Args&&...>) {
            const auto Pos = claimEnqueue();
            if (!Pos) [[unlikely]] {
                return false;
            }

            allocator_traits::construct(Allocator,
                                        std::addressof(InnerBuffer[*Pos & Mask]),
                                        std::forward<Args>(InArgs)...);
            publishEnqueue(*Pos);
            return true;
        }
        else {
            value_type Tmp(std::forward<Args>(InArgs)...); // 构造可能抛出: 尚未认领槽位
            return tryPush(std::move(Tmp));
        }
    }

    std::optional<value_type> tryPop() noexcept {
        size_type Pos = DequeuePos.load(std::memory_order_relaxed);
        while (true) {
            const size_type Idx = Pos & Mask;
            const size_type Seq = Sequence[Idx].load(std::memory_order_acquire);

            if (Seq != Pos + 1) [[unlikely]] {
                return std::nullopt; // 槽位未就绪(空)
            }

            if (DequeuePos.compare_exchange_weak(Pos,
                                                 Pos + 1,
                                                 std::memory_order_relaxed,
                                                 std::memory_order_relaxed)) {
                std::optional<value_type> Ret(std::in_place, std::move(InnerBuffer[Idx]));
                allocator_traits::destroy(Allocator, std::addressof(InnerBuffer[Idx]));

                // 释放槽位: 下一轮写入该槽位的生产者使用 Pos + Capacity
                Sequence[Idx].store(Pos + Capacity, std::memory_order_release);
                return Ret;
            }
        }
    }

    void clear() noexcept {
        // 前提: 所有生产者/消费者已停止
        if constexpr (std::is_trivially_destructible_v<value_type>) {
            EnqueuePos.store(0, std::memory_order_relaxed);
            DequeuePos.store(0, std::memory_order_relaxed);
            for (size_type I = 0; I < Capacity; ++I) {
                Sequence[I].store(I, std::memory_order_relaxed); // 恢复初始序列号
            }
        }
        else {
            while (auto Val = tryPop()) {
                (void) Val;
            }
        }
    }

    [[nodiscard]] bool isEmpty() const noexcept {
        return EnqueuePos.load(std::memory_order_relaxed) == DequeuePos.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool isFull() const noexcept {
        const size_type Enq = EnqueuePos.load(std::memory_order_relaxed);
        const size_type Deq = DequeuePos.load(std::memory_order_relaxed);
        return (Enq - Deq) >= Capacity;
    }

    [[nodiscard]] size_type getSize() const noexcept {
        const size_type Enq = EnqueuePos.load(std::memory_order_relaxed);
        const size_type Deq = DequeuePos.load(std::memory_order_relaxed);
        return Enq - Deq;
    }

    [[nodiscard]] size_type getCapacity() const noexcept {
        return Capacity;
    }

    [[nodiscard]] size_type getMaxSize() const noexcept {
        return allocator_traits::max_size(Allocator);
    }

    /// 线性化视图. 仅当所有线程均已停止时安全.
    [[nodiscard]] std::pair<std::span<T>, std::span<T>> getLinearizeViews() noexcept {
        const size_type TmpHead = DequeuePos.load(std::memory_order_relaxed);
        const size_type TmpTail = EnqueuePos.load(std::memory_order_relaxed);
        const size_type TmpSize = TmpTail - TmpHead;
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = TmpHead & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] std::pair<std::span<const T>, std::span<const T>> getLinearizeViews() const noexcept {
        const size_type TmpHead = DequeuePos.load(std::memory_order_relaxed);
        const size_type TmpTail = EnqueuePos.load(std::memory_order_relaxed);
        const size_type TmpSize = TmpTail - TmpHead;
        if (TmpSize == 0) {
            return {};
        }

        const size_type HeadIndex = TmpHead & Mask;
        const size_type FirstLen  = std::min(Capacity - HeadIndex, TmpSize);
        return {
            std::span<const T>(InnerBuffer + HeadIndex, FirstLen),
            std::span<const T>(InnerBuffer, TmpSize - FirstLen)
        };
    }

    [[nodiscard]] allocator_type getAllocator() const noexcept {
        return Allocator;
    }

private:
    alignas(CacheLineSize) std::atomic<size_type> EnqueuePos {0};
    alignas(CacheLineSize) std::atomic<size_type> DequeuePos {0};

    // 每个槽位的状态序列号(经外部分配器分配)
    slot_seqs_holder Sequence;
};

// SPSC
template <typename Ty, usize Capacity>
    requires std::is_trivially_copyable_v<Ty>
class double_buffer {
public:
    double_buffer() = default;

    double_buffer(const double_buffer&) = delete;

    double_buffer& operator=(const double_buffer&) = delete;

    double_buffer(double_buffer&& Other) noexcept = delete;

    double_buffer& operator=(double_buffer&& Other) noexcept = delete;

    ~double_buffer() = default;

    std::span<Ty, Capacity> getWritingBuffer() {
        return std::span {InnerBuffers[WriteIdx]};
    }

    [[nodiscard]] bool isCommitted() const noexcept {
        return SwapPending.load(std::memory_order_acquire);
    }

    // 生产者填充缓冲区, 提交交换请求
    bool commit() noexcept {
        if (isCommitted()) [[unlikely]] {
            return false;
        }
        const u64 NewFrameId = FrameId.fetch_add(1, std::memory_order_relaxed) + 1;

        SwapPending.store(true, std::memory_order_release);
        LastWriteFrameId = NewFrameId;
        return true;
    }

    u64 getCurrentWriteFrameId() const noexcept {
        return LastWriteFrameId;
    }

    void clearWriteBuffer() noexcept {
        std::memset(InnerBuffers[WriteIdx].data(), 0, sizeof(InnerBuffers[WriteIdx]));
    }

    // ============== Consumer 消费者接口 =============================
    bool trySwap() noexcept {
        if (!SwapPending.load(std::memory_order_acquire)) {
            return false;
        }

        WriteIdx        = 1 - WriteIdx;
        LastReadFrameId = LastWriteFrameId;
        SwapPending.store(false, std::memory_order_release);
        return true;
    }

    std::span<const Ty, Capacity> getReadBuffer() const noexcept {
        return std::span {InnerBuffers[1 - WriteIdx]};
    }

    u64 getCurrentReadFrameId() const noexcept {
        return LastReadFrameId;
    }


    bool hasNewFrame() const noexcept {
        const u64 Latest = FrameId.load(std::memory_order_acquire);
        return Latest > LastReadFrameId;
    }

    void clearReadBuffer() noexcept {
        std::memset(InnerBuffers[1 - WriteIdx].data(), 0, sizeof(InnerBuffers[1 - WriteIdx]));
    }

private:
    std::array<Ty, Capacity>                 InnerBuffers[2];
    usize                                    WriteIdx = 0;
    alignas(CacheLineSize) std::atomic<bool> SwapPending {false};
    alignas(CacheLineSize) std::atomic<u64>  FrameId {};

    u64 LastWriteFrameId {0}, LastReadFrameId {0};
};

} // namespace pebble::foundation

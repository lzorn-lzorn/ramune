#pragma once

#include <compare>
#include <concepts>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>
#include <foundation/exception.hpp>

namespace pebble::foundation {

// ─────────── 异常 ───────────
/**
 * @brief shared_ref 语义错误的异常类型(空指针等).
 * @note 经 raise<bad_shared_ref> 抛出: 消息含调用位置 [file:line];
 *       无异常构建下先经 GErrorObserver 记录再 std::abort().
 */
class bad_shared_ref : public std::exception {
public:
    bad_shared_ref() = default;

    explicit bad_shared_ref(std::string Message)
        : Message(std::move(Message)) {
    }

    const char* what() const noexcept override {
        return Message.c_str();
    }

private:
    std::string Message = "bad_shared_ref: null pointer";
};


template <typename Ty> class weak_ref;

// ─────────── shared_ref ───────────
template <typename Ty>
class shared_ref {
    static_assert(!std::is_void_v<Ty>, "shared_ref<void> is not supported");
    static_assert(!std::is_array_v<Ty>, "shared_ref<Ty[]> is not supported");

    template <typename Ut> friend class shared_ref;
    template <typename Ut> friend class weak_ref;

    Ty* Ptr = nullptr;                    // 不变量：Ptr != nullptr
    std::shared_ptr<const void> Ctrl;     // 控制块，负责生命周期（const void* 以兼容 const Ty）

public:
    using element_type = Ty;


    // 从 shared_ptr<Ty>：共享控制块，若为 null 抛 bad_shared_ref
    explicit shared_ref(std::shared_ptr<Ty> SharedPtr)
        : Ptr(SharedPtr.get()), Ctrl(std::move(SharedPtr)) {
        if (!Ptr) [[unlikely]] {
            raise<bad_shared_ref>("shared_ref: 从空 shared_ptr 构造被拒绝");
        }
    }

    // 从 shared_ptr<From>（From* → Ty*，上转型）：共享控制块
    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    explicit shared_ref(std::shared_ptr<From> SharedPtr)
        : Ptr(SharedPtr.get()), Ctrl(std::move(SharedPtr)) {
        if (!Ptr) [[unlikely]] {
            raise<bad_shared_ref>("shared_ref: 从空 shared_ptr 构造被拒绝");
        }
    }

    // 接管所有权，新建控制块；nullptr 抛异常
    explicit shared_ref(Ty* RawPointer) : Ptr(RawPointer) {
        if (!Ptr) [[unlikely]] {
            raise<bad_shared_ref>("shared_ref: 从空裸指针构造被拒绝");
        }
        Ctrl = std::shared_ptr<Ty>(RawPointer);
    }

    // 从 unique_ptr<From, Deleter>：接管所有权与 deleter（对应 C++11 的
    // shared_ptr(unique_ptr)，支持自定义 deleter 与上转型）；空指针抛
    // bad_shared_ref。先转 shared_ptr<Ty> 再委托：若控制块分配失败，
    // 所有权仍在 UniquePtr 内，不会泄漏。
    template <typename From, typename Deleter>
        requires std::convertible_to<typename std::unique_ptr<From, Deleter>::pointer, Ty*>
    explicit shared_ref(std::unique_ptr<From, Deleter>&& UniquePtr)
        : shared_ref(std::shared_ptr<Ty>(std::move(UniquePtr))) {
        if (!Ptr) [[unlikely]] {
            raise<bad_shared_ref>("shared_ref: 从空 unique_ptr 构造被拒绝");
        }
    }

    template <typename From>
        requires std::is_constructible_v<Ty, From>
                 && (!std::is_pointer_v<std::remove_cvref_t<From>>)
                 && (!std::is_convertible_v<From, std::shared_ptr<Ty>>)
                 && (!std::is_convertible_v<From, std::unique_ptr<Ty>>)
    explicit shared_ref(From&& Value)
        : shared_ref(std::make_shared<Ty>(std::forward<From>(Value))) {}

    template <typename... Args>
        requires std::is_constructible_v<Ty, Args...>
    explicit shared_ref(std::in_place_t, Args&&... Arguments)
        : shared_ref(std::make_shared<Ty>(std::forward<Args>(Arguments)...)) {}


    shared_ref(const shared_ref&) = default;

    shared_ref& operator=(const shared_ref&) = default;

    shared_ref(shared_ref&&) noexcept = default;

    shared_ref& operator=(shared_ref&&) noexcept = default;

    ~shared_ref() = default;

    // 转换拷贝（上转型：shared_ref<Derived> → shared_ref<Base>）
    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    shared_ref(const shared_ref<From>& Other)
        : Ptr(Other.Ptr), Ctrl(Other.Ctrl) {}

    // 转换移动（上转型，避免无谓的引用计数增减）
    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    shared_ref(shared_ref<From>&& Other) noexcept
        : Ptr(Other.Ptr), Ctrl(std::move(Other.Ctrl)) {}

    // 从 weak_ptr<From>（C++11 语义）：过期抛 std::bad_weak_ptr，与
    // std::shared_ptr 一致（经 raise 统一出口，无异常构建下 abort）
    template <typename From>
        requires std::convertible_to<From*, Ty*>
    explicit shared_ref(const std::weak_ptr<From>& WeakPtr)
        : shared_ref(lockWeakPointer(WeakPtr)) {}

    // 从 weak_ref<From>：同上
    template <typename From>
        requires std::convertible_to<From*, Ty*>
    explicit shared_ref(const weak_ref<From>& WeakRef)
        : shared_ref(lockWeakPointer(WeakRef.toWeakPtr())) {}

    // ── aliasing 构造（C++11）：共享控制块，但指向另一对象（如成员） ──
    // 与 std::shared_ptr 一致：不要求 From* 可转换为 Ty*，AliasPointer 可以是任意 Ty*
    template <typename From>
    shared_ref(const shared_ref<From>& Owner, Ty* AliasPointer)
        : Ptr(AliasPointer), Ctrl(Owner.Ctrl) {
        if (!Ptr) [[unlikely]] {
            raise<bad_shared_ref>("shared_ref: aliasing 构造的别名指针为空");
        }
    }

    template <typename From>
    shared_ref(std::shared_ptr<From> Owner, Ty* AliasPointer)
        : Ptr(AliasPointer), Ctrl(std::move(Owner)) {
        if (!Ptr || !Ctrl) [[unlikely]] {
            Ctrl.reset();
            raise<bad_shared_ref>("shared_ref: aliasing 构造的空指针被拒绝");
        }
    }

    // ─────────── 转换回 std::shared_ptr（共享同一控制块） ───────────

    // 使用 shared_ptr 的 aliasing 构造函数重建，共享同一控制块
    std::shared_ptr<Ty> toSharedPtr() const noexcept {
        return std::shared_ptr<Ty>(Ctrl, Ptr);
    }

    // 隐式转换，方便与 std::shared_ptr 交互（不会失败）
    operator std::shared_ptr<Ty>() const noexcept {
        return toSharedPtr();
    }

    // ─────────── 赋值 ───────────
    // 从 shared_ptr<From>：共享控制块；null 抛 bad_shared_ref 且 *this 保持不变
    template <typename From>
        requires std::convertible_to<From*, Ty*>
    shared_ref& operator=(std::shared_ptr<From> SharedPtr) {
        shared_ref Tmp(std::move(SharedPtr));
        swap(Tmp);
        return *this;
    }

    // C++23：std::shared_ptr::operator=(std::unique_ptr<Y,D>&&) 的 shared_ref 对应物
    // (N4950 [util.smartptr.shared.assign] (6))；空指针抛 bad_shared_ref
    template <typename From, typename Deleter>
        requires std::convertible_to<typename std::unique_ptr<From, Deleter>::pointer, Ty*>
    shared_ref& operator=(std::unique_ptr<From, Deleter>&& UniquePtr) {
        shared_ref Tmp(std::move(UniquePtr));
        swap(Tmp);
        return *this;
    }

    // ─────────── 访问 ───────────
    Ty& operator*()  const noexcept { return *Ptr; }
    Ty* operator->() const noexcept { return Ptr; }
    Ty* get()        const noexcept { return Ptr; }

    long use_count() const noexcept { return Ctrl.use_count(); }
    explicit operator bool() const noexcept { return Ptr != nullptr; }

    // ─────────── owner_before（C++11，基于控制块身份的排序） ───────────
    template <typename From>
    bool owner_before(const shared_ref<From>& Other) const noexcept {
        return Ctrl.owner_before(Other.Ctrl);
    }
    template <typename From>
    bool owner_before(const std::shared_ptr<From>& Other) const noexcept {
        return Ctrl.owner_before(Other);
    }
    template <typename From>
    bool owner_before(const std::weak_ptr<From>& Other) const noexcept {
        return Ctrl.owner_before(Other);
    }
    template <typename From>
    bool owner_before(const weak_ref<From>& Other) const noexcept {
        return Ctrl.owner_before(Other.WeakPtr);
    }

    void swap(shared_ref& Other) noexcept {
        std::swap(Ptr, Other.Ptr);
        Ctrl.swap(Other.Ctrl);
    }

    template <typename From>
        requires std::convertible_to<From*, Ty*>
    void reset(std::shared_ptr<From> SharedPtr) {
        shared_ref Tmp(std::move(SharedPtr));
        swap(Tmp);
    }

    template <typename From>
        requires std::convertible_to<From*, Ty*>
    void reset(From* RawPointer) {
        shared_ref Tmp(RawPointer);
        swap(Tmp);
    }

    // 与 operator=(unique_ptr) 对称；std::shared_ptr::reset 无此重载，属便利扩展
    template <typename From, typename Deleter>
        requires std::convertible_to<typename std::unique_ptr<From, Deleter>::pointer, Ty*>
    void reset(std::unique_ptr<From, Deleter>&& UniquePtr) {
        shared_ref Tmp(std::move(UniquePtr));
        swap(Tmp);
    }

private:
    // @brief weak_ptr 过期时经 raise 抛 std::bad_weak_ptr(带调用位置与观察者钩子).
    template <typename From>
    static std::shared_ptr<From> lockWeakPointer(const std::weak_ptr<From>& WeakPtr) {
        std::shared_ptr<From> Locked = WeakPtr.lock();
        if (!Locked) [[unlikely]] {
            raise<std::bad_weak_ptr>("shared_ref: 从过期 weak_ptr 构造被拒绝");
        }
        return Locked;
    }
};

template <typename Ty, typename... Args>
shared_ref<Ty> makeSharedRef(Args&&... Arguments) {
    return shared_ref<Ty>(std::in_place, std::forward<Args>(Arguments)...);
}

template <typename Ty>
void swap(shared_ref<Ty>& Lhs, shared_ref<Ty>& Rhs) noexcept {
    Lhs.swap(Rhs);
}

template <typename Ty, typename Ut>
    requires std::equality_comparable_with<Ty*, Ut*>
bool operator==(const shared_ref<Ty>& Lhs, const shared_ref<Ut>& Rhs) noexcept {
    return Lhs.get() == Rhs.get();
}

template <typename Ty>
bool operator==(const shared_ref<Ty>& Lhs, std::nullptr_t) noexcept {
    return Lhs.get() == nullptr;
}
template <typename Ty>
bool operator==(std::nullptr_t, const shared_ref<Ty>& Rhs) noexcept {
    return Rhs.get() == nullptr;
}

template <typename Ty, typename Ut>
    requires std::equality_comparable_with<Ty*, Ut*>
bool operator==(const shared_ref<Ty>& Lhs, const std::shared_ptr<Ut>& Rhs) noexcept {
    return Lhs.get() == Rhs.get();
}
template <typename Ty, typename Ut>
    requires std::equality_comparable_with<Ty*, Ut*>
bool operator==(const std::shared_ptr<Ut>& Lhs, const shared_ref<Ty>& Rhs) noexcept {
    return Lhs.get() == Rhs.get();
}

template <typename Ty, typename Ut>
    requires std::three_way_comparable_with<Ty*, Ut*>
auto operator<=>(const shared_ref<Ty>& Lhs, const shared_ref<Ut>& Rhs) noexcept {
    return Lhs.get() <=> Rhs.get();
}

// C++20: 与 nullptr 的三路比较（std::shared_ptr::operator<=>(nullptr_t) 对应物）
template <typename Ty>
auto operator<=>(const shared_ref<Ty>& Lhs, std::nullptr_t) noexcept {
    return Lhs.get() <=> static_cast<Ty*>(nullptr);
}
template <typename Ty>
auto operator<=>(std::nullptr_t, const shared_ref<Ty>& Rhs) noexcept {
    return static_cast<Ty*>(nullptr) <=> Rhs.get();
}

// 与 std::shared_ptr 的三路比较（与既有 == 重载对称）
template <typename Ty, typename Ut>
    requires std::three_way_comparable_with<Ty*, Ut*>
auto operator<=>(const shared_ref<Ty>& Lhs, const std::shared_ptr<Ut>& Rhs) noexcept {
    return Lhs.get() <=> Rhs.get();
}
template <typename Ty, typename Ut>
    requires std::three_way_comparable_with<Ty*, Ut*>
auto operator<=>(const std::shared_ptr<Ut>& Lhs, const shared_ref<Ty>& Rhs) noexcept {
    return Lhs.get() <=> Rhs.get();
}

template <typename Target, typename Source>
shared_ref<Target> static_pointer_cast(const shared_ref<Source>& Ref) {
    auto SharedPtr = std::static_pointer_cast<Target>(Ref.toSharedPtr());
    if (!SharedPtr) [[unlikely]] {
        raise<bad_shared_ref>("static_pointer_cast: 转换结果为空指针");
    }
    return shared_ref<Target>(std::move(SharedPtr));
}

template <typename Target, typename Source>
shared_ref<Target> const_pointer_cast(const shared_ref<Source>& Ref) {
    auto SharedPtr = std::const_pointer_cast<Target>(Ref.toSharedPtr());
    if (!SharedPtr) [[unlikely]] {
        raise<bad_shared_ref>("const_pointer_cast: 转换结果为空指针");
    }
    return shared_ref<Target>(std::move(SharedPtr));
}

// dynamic_cast 可能失败，返回 shared_ptr<Target>（允许为 null）
template <typename Target, typename Source>
std::shared_ptr<Target> dynamic_pointer_cast(const shared_ref<Source>& Ref) noexcept {
    return std::dynamic_pointer_cast<Target>(Ref.toSharedPtr());
}

// C++17: reinterpret_pointer_cast；输入非空时结果非空，但仍防御性检查
template <typename Target, typename Source>
shared_ref<Target> reinterpret_pointer_cast(const shared_ref<Source>& Ref) {
    auto SharedPtr = std::reinterpret_pointer_cast<Target>(Ref.toSharedPtr());
    if (!SharedPtr) [[unlikely]] {
        raise<bad_shared_ref>("reinterpret_pointer_cast: 转换结果为空指针");
    }
    return shared_ref<Target>(std::move(SharedPtr));
}

template <typename Ty>
class weak_ref {
    template <typename> friend class shared_ref;
    template <typename> friend class weak_ref;

    std::weak_ptr<Ty> WeakPtr;

public:
    using element_type = Ty;

    // 默认构造：空（合法状态）
    weak_ref() noexcept = default;
    weak_ref(const weak_ref&) noexcept = default;
    weak_ref& operator=(const weak_ref&) noexcept = default;
    weak_ref(weak_ref&&) noexcept = default;
    weak_ref& operator=(weak_ref&&) noexcept = default;

    // 从 shared_ref 构造：共享控制块，弱引用
    weak_ref(const shared_ref<Ty>& SharedRef) noexcept : WeakPtr(SharedRef.toSharedPtr()) {}

    // 从 shared_ptr 构造（可能为 null）
    weak_ref(const std::shared_ptr<Ty>& SharedPtr) noexcept : WeakPtr(SharedPtr) {}

    template <typename From>
        requires std::convertible_to<From*, Ty*>
    weak_ref(const std::shared_ptr<From>& SharedPtr) noexcept : WeakPtr(SharedPtr) {}

    // 从 weak_ptr 构造
    weak_ref(const std::weak_ptr<Ty>& WeakPtr) noexcept : WeakPtr(WeakPtr) {}

    // 转换构造（C++11 语义）：Derived → Base
    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    weak_ref(const std::weak_ptr<From>& WeakPtr) noexcept : WeakPtr(WeakPtr) {}

    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    weak_ref(const shared_ref<From>& SharedRef) noexcept : WeakPtr(SharedRef.toSharedPtr()) {}

    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    weak_ref(const weak_ref<From>& Other) noexcept : WeakPtr(Other.WeakPtr) {}

    template <typename From>
        requires std::convertible_to<From*, Ty*> && (!std::same_as<From, Ty>)
    weak_ref(weak_ref<From>&& Other) noexcept : WeakPtr(std::move(Other.WeakPtr)) {}

    // 转回 weak_ptr（与标准库互操作）
    std::weak_ptr<Ty> toWeakPtr() const noexcept { return WeakPtr; }
    operator std::weak_ptr<Ty>() const noexcept { return WeakPtr; }

    // 转换赋值（C++11: weak_ptr::operator=(shared_ptr<Y>) / operator=(weak_ptr<Y>)）
    template <typename From>
        requires std::convertible_to<From*, Ty*>
    weak_ref& operator=(const shared_ref<From>& SharedRef) noexcept {
        WeakPtr = SharedRef.toSharedPtr();
        return *this;
    }

    template <typename From>
        requires std::convertible_to<From*, Ty*>
    weak_ref& operator=(const weak_ref<From>& Other) noexcept {
        WeakPtr = Other.WeakPtr;
        return *this;
    }

    // ─── 观察器 ───
    bool expired()  const noexcept { return WeakPtr.expired(); }
    long use_count() const noexcept { return WeakPtr.use_count(); }

    std::optional<shared_ref<Ty>> isLockRef() const noexcept {
        if (auto SharedPtr = WeakPtr.lock()) {
            return shared_ref<Ty>(std::move(SharedPtr));
        }
        return std::nullopt;
    }

    std::shared_ptr<Ty> lock() const noexcept { return WeakPtr.lock(); }

    // ─── owner_before（C++11，基于控制块身份的排序） ───
    template <typename From>
    bool owner_before(const shared_ref<From>& Other) const noexcept {
        return WeakPtr.owner_before(Other.Ctrl);
    }
    template <typename From>
    bool owner_before(const std::shared_ptr<From>& Other) const noexcept {
        return WeakPtr.owner_before(Other);
    }
    template <typename From>
    bool owner_before(const std::weak_ptr<From>& Other) const noexcept {
        return WeakPtr.owner_before(Other);
    }
    template <typename From>
    bool owner_before(const weak_ref<From>& Other) const noexcept {
        return WeakPtr.owner_before(Other.WeakPtr);
    }

    void reset() noexcept { WeakPtr.reset(); }
    void swap(weak_ref& Other) noexcept { WeakPtr.swap(Other.WeakPtr); }
};

template <typename Ty>
void swap(weak_ref<Ty>& Lhs, weak_ref<Ty>& Rhs) noexcept {
    Lhs.swap(Rhs);
}

// ─────────── CTAD（C++17，对应 std::shared_ptr/weak_ptr 的推导指引） ───────────
template <typename Ty> shared_ref(std::shared_ptr<Ty>) -> shared_ref<Ty>;
template <typename Ty, typename Deleter> shared_ref(std::unique_ptr<Ty, Deleter>) -> shared_ref<Ty>;
template <typename Ty> shared_ref(std::weak_ptr<Ty>) -> shared_ref<Ty>;
template <typename Ty> shared_ref(weak_ref<Ty>) -> shared_ref<Ty>;
template <typename Ty> shared_ref(Ty*) -> shared_ref<Ty>;

template <typename Ty> weak_ref(const shared_ref<Ty>&) -> weak_ref<Ty>;
template <typename Ty> weak_ref(const std::shared_ptr<Ty>&) -> weak_ref<Ty>;
template <typename Ty> weak_ref(const std::weak_ptr<Ty>&) -> weak_ref<Ty>;
template <typename Ty> weak_ref(const weak_ref<Ty>&) -> weak_ref<Ty>;

template <typename Ty>
class enable_shared_ref_from_this : public std::enable_shared_from_this<Ty> {
    using base_type = std::enable_shared_from_this<Ty>;

public:
    // 返回 shared_ref<Ty>；失败抛 std::bad_weak_ptr（与标准一致）
    shared_ref<Ty> shared_from_this() {
        return shared_ref<Ty>(base_type::shared_from_this());
    }
    shared_ref<const Ty> shared_from_this() const {
        return shared_ref<const Ty>(base_type::shared_from_this());
    }

    // weak_from_this 返回 weak_ref（C++17 的 weak_from_this 语义）
    weak_ref<Ty> weak_from_this() noexcept {
        return weak_ref<Ty>(base_type::weak_from_this());
    }
    weak_ref<const Ty> weak_from_this() const noexcept {
        return weak_ref<const Ty>(base_type::weak_from_this());
    }
};

} // namespace pebble::foundation

// ─────────── std::hash（对应 std::hash<std::shared_ptr>） ───────────
// 注意：std::weak_ptr 无 std::hash 特化（C++26 才新增 owner_hash 成员），
// 故 weak_ref 亦不提供，与标准保持一致。
namespace std {
template <typename Ty>
struct hash<pebble::foundation::shared_ref<Ty>> {
    size_t operator()(const pebble::foundation::shared_ref<Ty>& Ref) const noexcept {
        return hash<Ty*>{}(Ref.get());
    }
};
} // namespace std

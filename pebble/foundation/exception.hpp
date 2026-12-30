#pragma once

#include <concepts>
#include <cstdlib>
#include <exception>
#include <format>
#include <iterator>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <foundation/type.hpp>


#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#  define HAS_EXCEPTIONS 1
#else
#  define HAS_EXCEPTIONS 0
#endif
inline constexpr bool GHasExceptionsFeature = HAS_EXCEPTIONS != 0;

namespace pebble::foundation {


template <typename... Args>
class located_format_string {
public:
    // Loc 走默认实参: 默认实参在调用方上下文求值, 才能取到 raise 调用点
    // (MSVC 在 consteval 构造体内调用 current() 会取到构造函数自身的位置).
    consteval located_format_string(const char *Fmt,
                                    std::source_location Loc = std::source_location::current())
        : Fmt(Fmt), Loc(Loc) {
        // 编译期校验格式串与实参类型匹配(与 std::format_string 相同的检查)
        (void) std::format_string<Args...>(Fmt);
    }

    constexpr operator std::format_string<Args...>() const noexcept {
        return Fmt;
    }

    std::format_string<Args...> Fmt;
    std::source_location        Loc;
};

/**
 * @brief 失败观察者 -----------------------------------------------------------
 * 所有 raise<E> 出口都会先经过这里(无异常构建在 abort 之前):
 * 宿主在此接入日志、崩溃转储或调试断点. 必须 noexcept, Msg 仅在调用期间有效.
 * 默认未安装 = 不记录. 宿主示例:
 *   GErrorObserver = [](std::string_view M, std::source_location L) noexcept {
 *       std::fprintf(stderr, "[pebble][error] %.*s @ %s:%u\n",
 *                    static_cast<i32>(M.size()), M.data(), L.file_name(), L.line());
 *       if (IsDebuggerPresent()) __debugbreak();  // 无异常构建: 直接停在出错帧
 *   };
*/
using error_observer = void (*)(std::string_view Message, std::source_location Loc) noexcept;
inline error_observer GErrorObserver = nullptr;
/**
 * @usage
 *   #include <windows.h>
 *   #include <cstdio>
 *   pebble::foundation::GErrorObserver =
 *     [](std::string_view M, std::source_location L) noexcept {
 *          std::fprintf(stderr, "[pebble][fatal] %.*s @ %s:%u\n",
 *          static_cast<int>(M.size()), M.data(),
 *          L.file_name(), L.line());
 *          if (IsDebuggerPresent())
 *              __debugbreak();   // 无异常构建: 停在出错帧
 *   };
 *   pebble::foundation::installTerminateObserver();
 */



// @brief 统一异常出口
template <typename ExceptionType, typename... Args>
[[noreturn]] void raise(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    static_assert(std::derived_from<ExceptionType, std::exception>,
                  "pebble::foundation::raise<E>: E 必须派生自 std::exception");
    static_assert(std::constructible_from<ExceptionType, std::string> ||
                      std::default_initializable<ExceptionType>,
                  "pebble::foundation::raise<E>: E 必须可从 std::string 构造或可默认构造");

    std::string Msg = std::format(static_cast<std::format_string<Args...>>(Fmt),
                                  std::forward<Args>(FmtArgs)...);
    (void) std::format_to(std::back_inserter(Msg), " [{}:{}]", Fmt.Loc.file_name(), Fmt.Loc.line());

    if (GErrorObserver) {
        GErrorObserver(Msg, Fmt.Loc);
    }
#if HAS_EXCEPTIONS
    if constexpr (std::constructible_from<ExceptionType, std::string>) {
        throw ExceptionType(std::move(Msg));
    }
    else {
        throw ExceptionType();
    }
#else
    std::abort();
#endif
}

/**
 * @brief 抛 std::out_of_range 的便捷封装
 * @param Fmt 编译期校验的格式串, 调用位置自动附加到异常消息
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseOutOfRange(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::out_of_range>(Fmt, std::forward<Args>(FmtArgs)...);
}

/**
 * @brief 抛 std::length_error 的便捷封装(容量请求超限等)
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseLengthError(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::length_error>(Fmt, std::forward<Args>(FmtArgs)...);
}

/**
 * @brief 抛 std::invalid_argument 的便捷封装
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseInvalidArgument(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::invalid_argument>(Fmt, std::forward<Args>(FmtArgs)...);
}

/**
 * @brief 抛 std::bad_alloc 的便捷封装(注意: 消息无法进入异常对象, 仅经观察者记录)
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseBadAlloc(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::bad_alloc>(Fmt, std::forward<Args>(FmtArgs)...);
}

/**
 * @brief 抛 std::overflow_error 的便捷封装
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseOverflow(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::overflow_error>(Fmt, std::forward<Args>(FmtArgs)...);
}

/**
 * @brief 抛 std::logic_error 的便捷封装
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseLogicError(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::logic_error>(Fmt, std::forward<Args>(FmtArgs)...);
}

/**
 * @brief 抛 std::runtime_error 的便捷封装
 * @note 无异常构建下先经 GErrorObserver 记录, 再调用 std::abort()
 */
template <typename... Args>
[[noreturn]] void raiseRuntimeError(located_format_string<std::type_identity_t<Args>...> Fmt, Args &&...FmtArgs) {
    raise<std::runtime_error>(Fmt, std::forward<Args>(FmtArgs)...);
}

// ---- 未捕获异常 / 无法展开前的最后注入点 ----------------------------------
// 安装 std::terminate 处理器: 无论异常开关, 程序因未捕获异常即将终止前,
// 都会先经过这里 —— 与 raise 共用 GErrorObserver(日志/断点/转储), 最后 abort.
// 异常开启构建: 尽力解码在途异常, what() 携带完整消息(含 raise 附的 [file:line]);
// 无异常构建: try/catch 本身是 ill-formed, 无法解码异常对象, 只能报告
// "uncaught exception". 注意: 异常穿过禁用异常的 TU 时局部析构不保证运行,
// scope_fail 此时不可靠 —— 本处理器是崩溃前唯一可靠的钩子.
[[nodiscard]] inline std::terminate_handler installTerminateObserver() {
    return std::set_terminate([]() noexcept {
        std::string Msg;
#if HAS_EXCEPTIONS
        const std::exception_ptr Ptr = std::current_exception();
        if (Ptr) {
            try {
                std::rethrow_exception(Ptr);
            }
            catch (const std::exception &E) {
                Msg = E.what();
            }
            catch (...) {
                Msg = "uncaught unknown exception";
            }
        }
        else {
            Msg = "std::terminate called (no active exception)";
        }
#else
        Msg = "uncaught exception (no-exceptions build)";
#endif
        if (GErrorObserver) {
            GErrorObserver(Msg, std::source_location{});
        }
        std::abort();
    });
}

template <typename Callable>
class [[nodiscard]] exit_guard {
public:
    explicit exit_guard(Callable &&F) noexcept(std::is_nothrow_move_constructible_v<Callable>)
        : Fn(std::move(F)) {
    }
    exit_guard(const exit_guard &)            = delete;
    exit_guard &operator=(const exit_guard &) = delete;
    ~exit_guard() {
        Fn();
    }
private:
    Callable Fn;
};


template <typename Callable>
class [[nodiscard]] fail_guard {
public:

    // std::uncaught_exceptions 的实现是实现定义的:
    // GCC: 会在禁用异常时返回 0;
    // MSVC: 会在禁用异常时 && 在使用 <thread> 时触发链接错误. 需要手动提供返回 nullptr 或 false 的桩来跳过
    // Clang: 则是明确不支持禁用异常
    explicit fail_guard(Callable &&F) noexcept(std::is_nothrow_move_constructible_v<Callable>)
#if HAS_EXCEPTIONS
        : Fn(std::move(F)), Uncaught(std::uncaught_exceptions()) { }
#else
    {
        (void)F;
    }
#endif
    fail_guard(const fail_guard &)            = delete;
    fail_guard &operator=(const fail_guard &) = delete;
    ~fail_guard() {
#if HAS_EXCEPTIONS
        if (std::uncaught_exceptions() > Uncaught) {
            Fn();
        }
#endif
    }
private:
#if HAS_EXCEPTIONS
    Callable Fn;
    i32 Uncaught;
#endif
};

template <typename Fn> exit_guard(Fn) -> exit_guard<Fn>;
template <typename Fn> fail_guard(Fn) -> fail_guard<Fn>;

}


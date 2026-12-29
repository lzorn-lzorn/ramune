#ifndef RAMUNE_COMMON_HPP
#define RAMUNE_COMMON_HPP

#include <exception>
#include <format>
#include <iterator>
#include <memory>
#include <new>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>

#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
#  include <immintrin.h> // _mm_pause
#elif defined(__aarch64__) || defined(__arm__)
#  include <arm_acle.h> // __yield
#endif

/**
 * @usage
 * // 自由函数
 * FORCE_INLINE int add(int a, int b) {
 *     return a + b;
 * }
 *
 * // 类内成员函数
 * struct Vec2 {
 *     float x, y;
 *
 *     FORCE_INLINE float lengthSq() const {
 *         return x * x + y * y;
 *     }
 * };
 *
 * // 类外定义的成员函数（宏放在定义处，而非声明处）
 * class Foo {
 * public:
 *     int bar(int x);
 * };
 *
 * FORCE_INLINE int Foo::bar(int x) {
 *     return x * 2;
 * }
 */
#if defined(_MSC_VER)
// MSVC 的 __forceinline 在递归调用, 函数体过大, 或者通过指针调用时编译器依旧会忽略
#   define FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
// GCC/Clang 如果无法内联则会直接报错
#   define FORCE_INLINE inline __attribute__((always_inline))
#else
#   define FORCE_INLINE
#endif

// 告诉编译器不要内联某个函数
// 这通常用于减少代码体积, 防止指令缓存抖动, 或确保某个函数在调试时有一个稳定的地址
#if defined(_MSC_VER)
#   define NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#   define NOINLINE __attribute__((noinline))
#else
#   define NOINLINE
#endif

/**
 * @usage:
 * //正确用法：X 是一个纯接口，永远不会被 new 出来
 * struct __declspec(novtable) X {
 *     virtual void mf() = 0;
 *     // 可以包含非虚的、有实现的成员函数，但通常接口类只放纯虚函数
 * };
 *
 * // Y 是具体实现类，它不应该加 novtable
 * struct Y : public X {
 *     void mf() override {  }
 * };
 *
 */
#if defined(_MSC_VER)
#   define INTERFACE __declspec(novtable)
#else
#   define INTERFACE
#endif

// 分支预测提示(热路径 if 使用, 不影响语义)
// 不同于 [[likely]] 和 [[unlikely]] LIKELY(x) 和 UNLIKELY(x) 可以精确到单个条件操作
// 例如: if (LIKELY(x()) && UNLIKELY(y())) { ... }
#if defined(__GNUC__) || defined(__clang__)
#   define LIKELY(x)   __builtin_expect(!!(x), 1)
#   define UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#   define LIKELY(x)   (x)
#   define UNLIKELY(x) (x)
#endif

// SIMD 并行指令 =========================================================
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#  define HAS_SSE2 1
#  include <emmintrin.h>
#  include <xmmintrin.h>
#  if defined(__FMA__)
#    include <immintrin.h>
#  endif
#elif defined(__ARM_NEON)
#  define HAS_NEON 1
#  include <arm_neon.h>
#else
#  define HAS_SCALAR 1
#endif

#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
#  define HAS_EXCEPTIONS 1
inline constexpr bool GHasExceptionsFeature = true;
#else
#  define HAS_EXCEPTIONS 0
inline constexpr bool GHasExceptionsFeature = false;
#endif

#if HAS_EXCEPTIONS
#  define TRY try
#  define CATCH(EVar) catch (const std::exception &EVar)
#  define CATCH_ALL catch (...)
#  define RETHROW throw
#else
#  define TRY if (true)
#  define CATCH(EVar) if (std::exception EVar; false)
#  define CATCH_ALL if (false)
#  define RETHROW std::terminate()
#endif

namespace pebble::foundation::impl{
template<typename Exception, typename... Args>
[[noreturn]] inline void raiseFormattedException(std::source_location Loc, std::format_string<Args...> Fmt, Args &&... FmtArgs) {
#if HAS_EXCEPTIONS
    std::string Msg = std::format(Fmt, std::forward<Args>(FmtArgs)...);
    (void) std::format_to(std::back_inserter(Msg), " [{}:{}]", Loc.file_name(), Loc.line());
    throw Exception(std::move(Msg));
#else
    (void) Loc;
    (void) Fmt;
    ((void) FmtArgs, ...);
    std::terminate();
#endif
}
}

#define THROW_FN_LIST(X)                                                             \
    X(throwOverFlowException,        std::overflow_error,   "std::overflow_error")   \
    X(throwOutOfRangeException,      std::out_of_range,     "std::out_of_range")     \
    X(throwInvalidArgumentException, std::invalid_argument, "std::invalid_argument") \
    X(throwLengthErrorException,     std::length_error,     "std::length_error")     \
    X(throwLogicErrorException,      std::logic_error,      "std::logic_error")      \
    X(throwRuntimeErrorException,    std::runtime_error,    "std::runtime_error")

#define DEFINE_THROW_FN_IMPL(FuncName, ExceptionType, DefaultMsg)                         \
    [[noreturn]] inline void FuncName(                                                    \
            const char *Msg = DefaultMsg,                                                 \
            std::source_location Loc = std::source_location::current()) {                 \
        pebble::foundation::impl::raiseFormattedException<ExceptionType>(Loc, "{}", Msg); \
    }                                                                                     \
    template <typename... Args>                                                           \
    [[noreturn]] inline void FuncName(                                                    \
            std::source_location Loc,                                                     \
            std::format_string<Args...> Fmt, Args &&...FmtArgs) {                         \
        pebble::foundation::impl::raiseFormattedException<ExceptionType>(                 \
                Loc, Fmt, std::forward<Args>(FmtArgs)...);                                \
    }

THROW_FN_LIST(DEFINE_THROW_FN_IMPL)

#undef DEFINE_THROW_FN_IMPL
#undef THROW_FN_LIST

namespace pebble::foundation{
[[noreturn]] inline void throwBadCastException() {
#if HAS_EXCEPTIONS
    throw std::bad_cast();
#else
    std::abort();
#endif
}

[[noreturn]] inline void throwBadVariantAccessException() {
#if HAS_EXCEPTIONS
    throw std::bad_variant_access();
#else
    std::abort();
#endif
}

[[noreturn]] inline void throwBadAllocException() {
#if HAS_EXCEPTIONS
    throw std::bad_alloc();
#else
    std::abort();
#endif
}
}

using i8    = std::int8_t;
using i16   = std::int16_t;
using i32   = std::int32_t;
using i64   = std::int64_t;
using u8    = std::uint8_t;
using u16   = std::uint16_t;
using u32   = std::uint32_t;
using u64   = std::uint64_t;
using f32   = float;
using f64   = double;
using usize = std::size_t;

namespace pebble{
#ifdef __cpp_lib_hardware_interference_size
inline constexpr size_t CacheLineSize = std::hardware_destructive_interference_size;
#else
inline constexpr size_t CacheLineSize = 64;
#endif

[[nodiscard]] constexpr bool isPowerOfTwo(size_t Value) noexcept {
    return (Value != 0 && (Value & (Value - 1)) == 0);
}

/**
 * @brief 向上对齐到 Alignment 的倍数.
 * @pre 前置条件(契约, 调用方保证):
 *       1. Alignment 非零且为 2 的幂;
 *       2. Value + Alignment - 1 不得回绕(加法可表示).
 *      不满足时行为未定义; debug 构建以断言在非 constexpr 路径拦截 ①/②.
 */
[[nodiscard]] constexpr size_t alignUp(size_t Value, size_t Alignment) noexcept {
    if !consteval {
        assert(isPowerOfTwo(Alignment));
        assert(Value <= SIZE_MAX - (Alignment - 1));
    }
    return (Value + Alignment - 1) & ~(Alignment - 1);
}

/**
 * @brief 向下对齐到 Alignment 的倍数.
 * @pre Alignment 非零且为 2 的幂(debug 构建断言拦截).
 */
[[nodiscard]] constexpr size_t alignDown(size_t Value, size_t Alignment) noexcept {
    if !consteval {
        // 等价于 if (!std::is_constant_evaluated())
        assert(isPowerOfTwo(Alignment));
    }
    return Value & ~(Alignment - 1);
}


// ---- 大小单位(二进制倍数) ----

inline constexpr size_t Kibibyte = 1024ULL;               ///< 1 KiB
inline constexpr size_t Mebibyte = 1024ULL * 1024;        ///< 1 MiB
inline constexpr size_t Gibibyte = 1024ULL * 1024 * 1024; ///< 1 GiB

inline void relax() noexcept {
#if (defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__))
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __yield();
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

template<class... Ts>
struct overloaded : Ts... {
    using Ts::operator()...;
};

template<class... Ts>
overloaded(Ts...) -> overloaded<Ts...>;
}


#endif //RAMUNE_COMMON_HPP

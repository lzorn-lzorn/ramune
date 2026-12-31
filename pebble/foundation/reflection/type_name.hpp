#pragma once
// type_name.hpp — 无 RTTI 的编译器内建类型名(反射身份键的提取处)。
//
// 反射系统整体不依赖 RTTI(-fno-rtti 兼容):这里不用 typeid / dynamic_cast,
// 而是从编译器内建宏中提取类型名:
//   GCC/Clang : __PRETTY_FUNCTION__ 的 "T = ..." 段
//   MSVC      : __FUNCSIG__ 的 "getTypeName<...>" 段
// 提取结果是编译期常量(constexpr), 供 type_id 的限定名与哈希使用。
//
// 与 event/impl/type_name.hpp 的差异: 本文件同时提供 constexpr 的
// getQualifiedNameOf(限定名) 与短名/命名空间拆分, 且不依赖任何 foundation 模块。

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
#include <foundation/common.hpp>

namespace foundation::reflection{
// ── 编译器内建类型名可用性特性宏(门控手动命名空间的交叉校验) ──
// MSVC: __FUNCSIG__; GCC/Clang: __PRETTY_FUNCTION__。其余编译器无内建类型名:
// 手动声明路径(REFLECT_*_NS)不受影响, 仅跳过静态交叉校验。
#if defined(_MSC_VER) || defined(__clang__) || defined(__GNUC__)
#define INFRA_REFLECT_HAS_BUILTIN_TYPENAME 1
#else
#define INFRA_REFLECT_HAS_BUILTIN_TYPENAME 0
#endif

// 返回 T 的编译器内建类型名(含命名空间限定, 可能带 struct/class/enum 前导)。
// @note 分支顺序: __clang__ 先于 _MSC_VER —— clang-cl 同时定义二者, 但它的
//       __PRETTY_FUNCTION__ 与 clang 同格式, 而 __FUNCSIG__ 与 MSVC 格式不同。
template <typename Ty>
[[nodiscard]] constexpr std::string_view getTypeName() noexcept {
#if defined(__clang__) || defined(__GNUC__)
    // __PRETTY_FUNCTION__ 格式(不依赖模板形参名):
    //   clang: "... getTypeName() [Ty = capella::demo::Vec3]"
    //   gcc  : "... getTypeName() [with Ty = capella::demo::Vec3; ...]"
    // 定位最后一个 '[' 之后的 " = " 段
    const std::string_view Signature = __PRETTY_FUNCTION__;
    const usize            Bracket   = Signature.rfind('[');
    if (Bracket == std::string_view::npos) {
        return Signature;
    }
    const usize Eq = Signature.find(" = ", Bracket);
    if (Eq == std::string_view::npos) {
        return Signature;
    }
    const usize NameBegin = Eq + 3;
    usize       NameEnd   = Signature.find(';', NameBegin);
    if (NameEnd == std::string_view::npos) {
        NameEnd = Signature.find(']', NameBegin);
    }
    if (NameEnd == std::string_view::npos) {
        NameEnd = Signature.size();
    }
    return Signature.substr(NameBegin, NameEnd - NameBegin);
#elif defined(_MSC_VER)
    // __FUNCSIG__: "... getTypeName<struct testmath::Vec2>(void)"
    const std::string_view     Signature = __FUNCSIG__;
    constexpr std::string_view Prefix    = "getTypeName<";
    const usize                Start     = Signature.find(Prefix);
    if (Start == std::string_view::npos) {
        return Signature;
    }
    const usize NameBegin = Start + Prefix.size();
    const usize NameEnd   = Signature.find(">(", NameBegin);
    if (NameEnd == std::string_view::npos) {
        return Signature.substr(NameBegin);
    }
    return Signature.substr(NameBegin, NameEnd - NameBegin);
#else
    return "?";
#endif
}

// 去除前导的 struct/class/enum 关键字与首尾空白, 得到规范限定名。
[[nodiscard]] constexpr std::string_view stripTypeName(std::string_view Name) noexcept {
    for (const std::string_view Prefix : {"struct ", "class ", "enum "}) {
        if (Name.starts_with(Prefix)) {
            Name.remove_prefix(Prefix.size());
            break;
        }
    }
    while (!Name.empty() && Name.front() == ' ') {
        Name.remove_prefix(1);
    }
    while (!Name.empty() && Name.back() == ' ') {
        Name.remove_suffix(1);
    }
    return Name;
}

/**
 * @brief 编译期限定名(逻辑唯一键): "ns::Vec3"
 * @tparam Ty 目标类型
 * @return 指向编译期字符串常量的视图(内容稳定, 跨构建由编译器保证)
 * @note 纯内建路径(不读用户声明); 手动命名空间路径见 getReflectQualifiedNameOf
 */
template <typename Ty>
[[nodiscard]] constexpr std::string_view getQualifiedNameOf() noexcept {
    return stripTypeName(getTypeName<Ty>());
}

// ── 手动声明优先的限定名 ──
// REFL_TYPE 宏把 "ns::Name" 以纯字符串字面量写入 Ty::reflect_qualified ——
// 严格可移植(不依赖任何编译器扩展); 内建提取仅作未注册类型的兜底与拼写校验。

template <typename Ty, typename = void>
struct has_reflect_qualified : std::false_type {
};

template <typename Ty>
struct has_reflect_qualified<Ty, std::void_t<decltype(Ty::reflect_qualified)>> : std::true_type {
};

/**
 * @brief 类型限定名: 优先读用户手动声明(Ty::reflect_qualified), 无声明回退内建提取
 * @tparam Ty 目标类型(读取 reflect_qualified 时须完整; 反射注册期已满足)
 */
template <typename Ty>
[[nodiscard]] constexpr std::string_view getReflectQualifiedNameOf() noexcept {
    if constexpr (has_reflect_qualified<Ty>::value) {
        return Ty::reflect_qualified;
    }
    else {
        return getQualifiedNameOf<Ty>();
    }
}

/**
 * @brief 短名: 限定名最后一个 "::" 之后的部分("ns::Vec3" -> "Vec3")
 * @param QualifiedName 限定名
 * @return 拥有字符串(运行期构造)
 */
[[nodiscard]] inline std::string getShortNameOf(std::string_view QualifiedName) {
    const usize Pos = QualifiedName.rfind("::");
    return std::string(Pos == std::string_view::npos
                           ? QualifiedName
                           : QualifiedName.substr(Pos + 2)
                      );
}

/**
 * @brief 命名空间列表: "ns::inner::Vec3" -> {"ns", "inner"}(运行期构造)
 * @param QualifiedName 限定名
 * @return 命名空间段(不含类型短名)
 */
[[nodiscard]] inline std::vector<std::string> getNamespaceListOf(std::string_view QualifiedName) {
    std::vector<std::string> Namespaces;
    usize                    Begin = 0;
    while (true) {
        const usize Pos = QualifiedName.find("::", Begin);
        if (Pos == std::string_view::npos) {
            break;
        }
        Namespaces.emplace_back(QualifiedName.substr(Begin, Pos - Begin));
        Begin = Pos + 2;
    }
    return Namespaces;
}
} // namespace foundation::impl

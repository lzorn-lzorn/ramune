#pragma once
// attribute_set.hpp — 用户注解(结构化、按消费者前缀、可合并)。
//
// 属性是"自动化能用"与"自动化好用"的分界线: 反射的自动化必须留出用户
// 干预口(重命名/排除/只读/默认值/优先级/文档)。核心键不带前缀; 消费者
// 专属扩展键用 "serde::xxx" / "ui::xxx" 形式, 互不污染。
//
// 与 C++26 反射的契约(两层架构的"tag 通道"):
//   C++23 编译器对无法识别的属性一律忽略, 因此凡 C++26 反射能在声明上
//   记录的信息([[reflection::...]] 与标准属性), 在 C++23 的动态反射里必须
//   经本 attribute_set **手动携带**(条目宏的可选 Attrs 参数就是这条通道)。
//   C++26 生产者落地时, 把声明属性翻译成相同的键写入同一 attribute_set,
//   消费端(serde/Lua/WasmHostABI/编辑器)不感知差异 —— 手动通道与语言
//   内建反射在此汇合。

#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>
#include <foundation/common.hpp>

namespace foundation{
/**
 * @brief 属性值(封闭集合: 空/布尔/整型/浮点/字符串)
 */
using attribute_value = std::variant<std::monostate, bool, i64, f64, std::string>;

/**
 * @brief 一条属性(键 + 值)
 */
struct attribute {
    std::string     Key;
    attribute_value Value;
};

/**
 * @brief 生成属性列表(供注册宏展开; 空参 = 空列表)
 * @tparam Items 属性(可变, 均须为 attribute)
 * @param Args 属性实参
 * @return 属性向量
 */
template <typename... Items>
    requires(std::same_as<std::decay_t<Items>, attribute> && ...)
[[nodiscard]] inline std::vector<attribute> makeAttrs(Items... Args) {
    return std::vector<attribute> {std::move(Args)...};
}

// ---- 核心属性工厂(宏可用; 字符串值均为字面量拷贝) ----
[[nodiscard]] inline attribute attrName(std::string_view Name) {
    return attribute {"name", std::string {Name}};
}

[[nodiscard]] inline attribute attrExclude() {
    return attribute {"exclude", std::monostate {}};
}

[[nodiscard]] inline attribute attrReadonly() {
    return attribute {"readonly", std::monostate {}};
}

[[nodiscard]] inline attribute attrProperty() {
    return attribute {"property", std::monostate {}};
}

[[nodiscard]] inline attribute attrPriority(i64 Priority) {
    return attribute {"priority", Priority};
}

[[nodiscard]] inline attribute attrPolicy(std::string_view Policy) {
    return attribute {"policy", std::string {Policy}};
}

[[nodiscard]] inline attribute attrCtor(std::string_view Name) {
    return attribute {"ctor", std::string {Name}};
}

[[nodiscard]] inline attribute attrDoc(std::string_view Doc) {
    return attribute {"doc", std::string {Doc}};
}

// ---- serde 消费者专属属性("serde::" 前缀扩展键) ----
// 属性由反射注册条目携带, 序列化层(SerdeReflect/SerdeBinaryEngine)读取:
//   * serde::schema_version — 类型级 schema 版本(int64, >= 0); 参与二进制
//     对象头与反序列化的"新于读者则拒绝"校验;
//   * serde::binary_block — 字段级标记: std::vector<T>(T 平凡可拷贝)按
//     "长度前缀 + 原始字节"整体序列化, 不逐元素装箱(顶点/索引/曲线块).

[[nodiscard]] inline attribute attrSerdeSchemaVersion(i64 Version) {
    return attribute {"serde::schema_version", Version};
}

[[nodiscard]] inline attribute attrSerdeBinaryBlock() {
    return attribute {"serde::binary_block", std::monostate {}};
}

/**
 * @brief 属性列表(保持声明序; 重复键时最近声明者胜)
 */
class attribute_set {
public:
    attribute_set() = default;

    explicit attribute_set(std::vector<attribute> Entries)
        : Entries(std::move(Entries)) {
    }

    /**
     * @brief 追加一条属性
     * @param Entry 属性
     */
    void add(attribute Entry) {
        Entries.push_back(std::move(Entry));
    }

    /**
     * @brief 按键取值(最近声明者胜; 类型不符视为无)
     * @tparam T 期望值类型(monostate/bool/i64/f64/std::string)
     * @param Key 键
     * @return 命中且类型匹配时的值
     */
    template <typename T>
    [[nodiscard]] std::optional<T> get(std::string_view Key) const {
        for (auto It = Entries.rbegin(); It != Entries.rend(); ++It) {
            if (It->Key == Key) {
                if (const T* Value = std::get_if<T>(&It->Value)) {
                    return *Value;
                }
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    /**
     * @brief 是否含指定键
     * @param Key 键
     * @return 是否含
     */
    [[nodiscard]] bool has(std::string_view Key) const {
        for (auto It = Entries.rbegin(); It != Entries.rend(); ++It) {
            if (It->Key == Key) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief 按前缀过滤(消费者专属扩展键)
     * @param KeyPrefix 前缀("serde::")
     * @return 命中的属性指针(声明序)
     */
    [[nodiscard]] std::vector<const attribute*> all(std::string_view KeyPrefix) const {
        std::vector<const attribute*> Out;
        for (const attribute& Entry : Entries) {
            if (Entry.Key.starts_with(KeyPrefix)) {
                Out.push_back(&Entry);
            }
        }
        return Out;
    }

    /**
     * @brief 原始条目(声明序, 只读)
     * @return 属性向量
     */
    [[nodiscard]] const std::vector<attribute>& entries() const noexcept {
        return Entries;
    }

    [[nodiscard]] usize size() const noexcept {
        return Entries.size();
    }

private:
    std::vector<attribute> Entries;
};
} // namespace foundation

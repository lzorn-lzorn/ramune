# Pictor
Pictor 是一个游戏引擎框架, 其设计的基础高度模块化, 即不强迫开发者使用他本不需要的功能.
不同的 engine 其实暗示了不同的游戏类型和开发流程, Pictor 不会强制要求这一点, 即便我们也提供了编辑器和引擎模块, 但是他们都是使用基础模块构建的, 也可以通过编译选项而关闭

# 命名规范
函数命名, 变量命名, 文件命名要有描述性, 少用缩写. 对于特殊前缀应该提前约定

## 代码命名
### 类型, TypeTrait, Concept
类型, TypeTrait 表示类型语义使用蛇形命名法, 但是对于类型形参 `template <typename Ty>` 使用大驼峰(例外)
对于 Concept 使用 蛇形命名法, 并且有两种语义:
1. 纯名词或者名词性短语 用于表示一种分类.
2. 形容词表示 xxx化, 具有xxx能力的 -able, -ible, -ile 后缀.

主要是为了区别类内的类型实参和常量
```Cpp
template <typename Ty>
struct type_a {
    using pointer = Ty*;
    using const_pointer = const Ty*;
    using value_type = Ty;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;

    using tarits = Ty::tarits;
};
```

但是对于枚举是用 E- 开头的大驼峰

### 函数形参, 局部变量, 成员变量
全局常量, 函数形参, 变量, 成员变量表示值语义使用大驼峰命名. 表示名词语义.
注意: 不要使用 `_` 结尾, 要使用更具有语义性的命名方案. 例如 类名相对变量名更一般, 而变量名应该更具体, 但是不要用下划线结 尾

```Cpp
constexpr int32_t MaxSupportedNumber = 100; 
```
对于全局变量使用 G- 开头
```cpp
enum class EState {
    Start,
    End,
    Hold
};
```
并且应该使用 `enum class` 而不是 `enum`
使用特定的字母开头用于表示该值的特殊作用:
- G- : 全局对象

对于变量类型的修饰例如 `const`, 应该写在 类型右侧, 例如 `int32_t const&`. 不需要写 `std::size_t` 直接写 `size_t` 即可
对于 `int` 应该写明具体是几位 int, 例如 `int32_t`, `uint16_t` 也均不需要写 `std::`

### 函数, 成员函数, lambda
函数, 成员函数, 使用小驼峰且动词, 介词, 动词短语开头, 表示动作. 

同时 lambda 使用大驼峰(当作变量处理)
常见的情况:
- 表示获取语义使用 get 开头, 如果可以使用一个名词则可以省略函数名, 例如 `std::string name()` 此时 get- 可以省略; get 语义会暗示复杂度为 `O(1)`;
- 表示查找语言使用 find 开头, 同时其暗示复杂度至少为 `O(n)`
- 表示执行语义使用 do 开头, 例如返回 `void` 或者 C 风格将返回值存入参数中的情况
- 表示谓词使用一般疑问词开头, 例如返回 `bool`, 或是 `std::optional` 的函数, 不完全如此因为有的函数即便返回 `bool` 或 `std::optional` 也不是谓词函数, 主要参考语义
- 表示转换语义可以使用 as 开头
- 执行异步获取操作使用 fetch 开头 
- 执行解析, 映射, 或者把不透明对象翻译成实际对象的方式使用 resolve 开头
- 获取一个不透明句柄, 使用 obtain 开头
- update 增量更新
- refresh 全量更新

- 如果存在与标准交互时可以与标准一致(常见于基础库中, 例如 `max_size()`)
- 如果只有一个名词则省略 `get-` 而直接使用该名词即可. 例如 `size()` 而不是 `getSize()`

api 完整注释格式:
```
/**
 * @brief API 行为
 * @tparam 泛型类型参数, 含义;
 * @param 参数1 含义; 有效输入范围
 * @return 返回值含义和有效返回范围
 * @note 注意事项
 */
```
如果返回值为 `void` 则无需写 `@return`, 参数也是同理.

### API 设计
其总体原则为 **将运行时错误尽可能提升至编译期**. 同时要使用更解耦的方式. 对函数而言, 应该使用模板对 API 行为进行
约束. 例如
```cpp
template <typename ForwardIteratorType,
    typename std::enable_if_t<std::is_base_of_v<std::forward_iterator, ForwardIteratorType>>* = nullptr, // 约束迭代器类型
    typename std::enable_if_t<std::is_same_v<ForwardIteratorType::value_type, MuValueType>>* = nullptr // 约束迭代器值类型
>
void doForeach(ForwardIteratorType Begin, ForwardIteratorType End) noexcept
{
// ...
}
```
或者
```cpp
template <typename ContainerType,
    typename ForwardIteratorType = ContainerType::const_iterator, // 约束访问权限
    typename std::enable_if_t<std::is_base_of_v<std::forward_iterator, ContainerType::iterator>>* = nullptr, // 约束迭代器类型
    typename std::enable_if_t<std::is_same_v<ContainerType::value_type, MuValueType>>* = nullptr // 约束迭代器值类型
>
void doForeach(ContainerType Container) noexcept
{
// 内部使用 Container.begin(), Container.end()
}
```
如果支持 C++20 则应该使用 `require` 子句已经 `ranges`
```cpp
template <typename ForwardIteratorType>
    requires std::forward_iterator<ForwardIteratorType>
          && std::same_as<std::iter_value_t<ForwardIteratorType>, MuValueType>
void doForeach(ForwardIteratorType Begin, ForwardIteratorType End) noexcept
{
    // ...
}
```
或者
```cpp
template <typename ContainerType,
          typename ForwardIteratorType = typename ContainerType::const_iterator>
    requires std::forward_iterator<typename ContainerType::iterator>
          && std::same_as<typename ContainerType::value_type, MuValueType>
void doForeach(ContainerType Container) noexcept
{
    // 内部使用 std::ranges::begin(Container), std::ranges::end(Container)
}
```
### 命名空间
命名空间 (namespace) 应该使用 **一个小写单词** 表示. 虽然你不需要吝啬命名空间的使用, 但
也应该确实其含义以免多级命名空间过长的情况, 大致控制在三级(不用非要用满三级):

**主名称空间::系统名称空间::内部模块名称空间** 例如: `pebble::foundation::memory`
其中 `pebble` 是引擎的系统命名空间, `foundation` 是引擎的一个模块, 而 `memory` 是一个内部模块, 不对外暴露



## 代码风格
优先使用 C++20 之后提供的特性:

- 优先使用 ranges 算法
- 优先使用 指定初始化器(designated initializer)

- 优先使用 `{}`(直接列表初始化) 或者 `= {}`(拷贝列表初始化), 两者同时可以预防窄化转换, 同时后者还可以阻止自动调用 `explicit` 构造函数.
> [note]: 但是 `= {}` 在配合 `auto` 往往会被推导为 `std::initializer_list`

关于异常和错误码:
简单来说, 两者的使用取决于该错误的触发频率, 在小于万分之一触发的错误使用 exception, 反之则使用 `std::excepted`.

## 目录
目录统一使用全小写的下划线来命名, 因为有的文件系统是不区别大小写的, 统一使用小写来防止不必要的问题
内部实现的目录可以选择为 impl, 当然也可以使用更具有语义的名字

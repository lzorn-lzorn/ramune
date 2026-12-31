#pragma once

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>
#include <foundation/math/fast_math.hpp>

namespace pebble::foundation{
template<arithmetic Ty, usize Dimensions>
struct vec;

/**
 * @brief vec 的类型特征提取
 * @tparam VectorType 向量类型
 */
template<typename VectorType>
struct VectorTraits;

template<arithmetic Ty, usize DimensionsValue>
struct VectorTraits<vec<Ty, DimensionsValue> > {
    using value_type                  = Ty;
    static constexpr usize Dimensions = DimensionsValue;
};

namespace impl{
/**
 * @brief 饱和数值转换: 浮点 -> 整型越界时饱和到目标类型极值(避免转换 UB)
 */
template<typename To, typename From>
[[nodiscard]] constexpr To saturatingCast(From Value) noexcept {
    if constexpr (std::is_floating_point_v<From> && std::is_integral_v<To>) {
        constexpr auto Min = static_cast<f64>(std::numeric_limits<To>::min());
        constexpr auto Max = static_cast<f64>(std::numeric_limits<To>::max());
        if (static_cast<f64>(Value) >= Max) {
            return std::numeric_limits<To>::max();
        }
        if (static_cast<f64>(Value) <= Min) {
            return std::numeric_limits<To>::min();
        }
        return static_cast<To>(Value);
    }
    else {
        return static_cast<To>(Value);
    }
}
} // namespace impl

/**
 * @brief 定长数值向量
 * @tparam Ty 分量类型(整型或浮点型)
 * @tparam DimensionsValue 维度数, 至少为 1
 */
template<arithmetic Ty, usize DimensionsValue>
struct vec {
    static_assert(DimensionsValue > 0, "A vector must have at least one component.");

    using value_type      = Ty;
    using reference       = value_type &;
    using const_reference = value_type const &;
    using size_type       = usize;
    // 长度/归一化使用的实类型: 浮点向量取自身, 整型向量提升为 f32
    using real_type       = std::common_type_t<value_type, f32>;

    static constexpr usize Dimensions = DimensionsValue;
    // 尺寸为 16 的整数倍时提升为 16 字节对齐(SIMD 友好); 布局尺寸不变
    static constexpr size_type StorageAlignment =
        (sizeof(std::array<value_type, Dimensions>) % 16 == 0)
            ? 16
            : alignof(std::array<value_type, Dimensions>);

    alignas(StorageAlignment) std::array<value_type, Dimensions> Coordinates{};

    constexpr vec() = default;

    /**
     * @brief 用单个值填充全部分量
     * @param Value 填充值
     */
    explicit constexpr vec(value_type Value) {
        Coordinates.fill(Value);
    }

    /**
     * @brief 从 std::array 构造(允许其它算术类型, 隐式转换)
     * @tparam Other 源分量类型
     * @param Values 源分量数组
     */
    template<arithmetic Other>
        requires std::convertible_to<Other, value_type>
    constexpr vec(std::array<Other, Dimensions> const &Values) {
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Coordinates[Index] = static_cast<value_type>(Values[Index]);
        }
    }

    /**
     * @brief 从 C 数组构造(允许其它算术类型, 隐式转换)
     * @tparam Other 源分量类型
     * @param Values 源分量数组
     */
    template<arithmetic Other>
        requires std::convertible_to<Other, value_type>
    constexpr vec(Other const (&Values)[Dimensions]) {
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Coordinates[Index] = static_cast<value_type>(Values[Index]);
        }
    }

    /**
     * @brief 从逐分量参数构造, 参数个数必须等于维度数
     * @tparam Components 分量参数类型(均可转换为 value_type)
     * @param Values 各分量值
     */
    template<typename... Components>
        requires (sizeof...(Components) == Dimensions) && (std::convertible_to<Components, value_type> && ...)
    constexpr vec(Components &&... Values)
        : Coordinates{static_cast<value_type>(std::forward<Components>(Values))...} {
    }

    [[nodiscard]] constexpr reference operator[](size_type Index) noexcept {
        return Coordinates[Index];
    }

    [[nodiscard]] constexpr const_reference operator[](size_type Index) const noexcept {
        return Coordinates[Index];
    }

    [[nodiscard]] constexpr reference x() noexcept
        requires (Dimensions >= 1) {
        return Coordinates[0];
    }

    [[nodiscard]] constexpr const_reference x() const noexcept
        requires (Dimensions >= 1) {
        return Coordinates[0];
    }

    [[nodiscard]] constexpr reference y() noexcept
        requires (Dimensions >= 2) {
        return Coordinates[1];
    }

    [[nodiscard]] constexpr const_reference y() const noexcept
        requires (Dimensions >= 2) {
        return Coordinates[1];
    }

    [[nodiscard]] constexpr reference z() noexcept
        requires (Dimensions >= 3) {
        return Coordinates[2];
    }

    [[nodiscard]] constexpr const_reference z() const noexcept
        requires (Dimensions >= 3) {
        return Coordinates[2];
    }

    [[nodiscard]] constexpr reference w() noexcept
        requires (Dimensions >= 4) {
        return Coordinates[3];
    }

    [[nodiscard]] constexpr const_reference w() const noexcept
        requires (Dimensions >= 4) {
        return Coordinates[3];
    }

    /**
     * @brief 底层连续存储指针(缓冲上传/序列化互操作)
     */
    [[nodiscard]] constexpr value_type *data() noexcept {
        return Coordinates.data();
    }

    [[nodiscard]] constexpr value_type const *data() const noexcept {
        return Coordinates.data();
    }

    /**
     * @brief 用单个值填充的向量
     * @param Value 填充值
     * @return 全部分量为 Value 的向量
     */
    [[nodiscard]] static constexpr vec fill(value_type Value) noexcept {
        return vec(Value);
    }

    /**
     * @brief 零向量
     */
    [[nodiscard]] static constexpr vec zero() noexcept {
        return vec(value_type{});
    }

    /**
     * @brief 全 1 向量
     */
    [[nodiscard]] static constexpr vec one() noexcept {
        return vec(value_type{1});
    }

    /**
     * @brief 全分量为该类型最小值的向量
     */
    [[nodiscard]] static constexpr vec min() noexcept {
        return vec(std::numeric_limits<value_type>::lowest());
    }

    /**
     * @brief 全分量为该类型最大值的向量
     */
    [[nodiscard]] static constexpr vec max() noexcept {
        return vec(std::numeric_limits<value_type>::max());
    }

    /**
     * @brief 指定轴的单位向量(仅该轴分量为 Magnitude)
     * @param Axis 轴索引; 越界时返回零向量
     * @param Magnitude 该轴分量值; 默认 1
     */
    [[nodiscard]] static constexpr vec axis(size_type Axis, value_type Magnitude = value_type{1}) noexcept {
        vec Result{};
        if (Axis < Dimensions) {
            Result[Axis] = Magnitude;
        }
        return Result;
    }

    [[nodiscard]] static constexpr vec axisX() noexcept
        requires (Dimensions >= 1) {
        return axis(0);
    }

    [[nodiscard]] static constexpr vec axisY() noexcept
        requires (Dimensions >= 2) {
        return axis(1);
    }

    [[nodiscard]] static constexpr vec axisZ() noexcept
        requires (Dimensions >= 3) {
        return axis(2);
    }

    [[nodiscard]] static constexpr vec axisW() noexcept
        requires (Dimensions >= 4) {
        return axis(3);
    }

    [[nodiscard]] constexpr vec operator+() const noexcept {
        return *this;
    }

    [[nodiscard]] constexpr vec operator-() const noexcept {
        vec Result{};
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Result[Index] = -Coordinates[Index];
        }
        return Result;
    }

    constexpr vec &operator+=(vec const &Other) noexcept {
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Coordinates[Index] += Other[Index];
        }
        return *this;
    }

    constexpr vec &operator-=(vec const &Other) noexcept {
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Coordinates[Index] -= Other[Index];
        }
        return *this;
    }

    constexpr vec &operator*=(vec const &Other) noexcept {
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Coordinates[Index] *= Other[Index];
        }
        return *this;
    }

    constexpr vec &operator/=(vec const &Other) noexcept {
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Coordinates[Index] /= Other[Index];
        }
        return *this;
    }

    constexpr vec &operator+=(value_type Value) noexcept {
        for (value_type &Component: Coordinates) {
            Component += Value;
        }
        return *this;
    }

    constexpr vec &operator-=(value_type Value) noexcept {
        for (value_type &Component: Coordinates) {
            Component -= Value;
        }
        return *this;
    }

    constexpr vec &operator*=(value_type Value) noexcept {
        for (value_type &Component: Coordinates) {
            Component *= Value;
        }
        return *this;
    }

    constexpr vec &operator/=(value_type Value) noexcept {
        for (value_type &Component: Coordinates) {
            Component /= Value;
        }
        return *this;
    }

    /**
     * @brief 长度的平方(各分量平方和)
     * @note 整型向量在提升的实类型中累加, 避免整型溢出 UB; 结果经饱和转换
     *       转回 value_type(超出整型范围时饱和到极值)
     */
    [[nodiscard]] constexpr value_type calLengthSquared() const noexcept {
        real_type Result{};
        for (value_type const Component: Coordinates) {
            Result += static_cast<real_type>(Component) * static_cast<real_type>(Component);
        }
        return impl::saturatingCast<value_type>(Result);
    }

    /**
     * @brief 点积
     * @param Other 另一向量
     * @note 整型向量在提升的实类型中累加, 避免整型溢出 UB; 结果饱和转换
     */
    [[nodiscard]] constexpr value_type dot(vec const &Other) const noexcept {
        real_type Result{};
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            Result += static_cast<real_type>(Coordinates[Index]) * static_cast<real_type>(Other[Index]);
        }
        return impl::saturatingCast<value_type>(Result);
    }

    /**
     * @brief 向量长度(模)
     * @return 浮点/整型分别返回对应实类型的长度
     */
    [[nodiscard]] constexpr real_type length() const noexcept {
        return std::sqrt(static_cast<real_type>(calLengthSquared()));
    }

    /**
     * @brief 到另一向量的距离
     */
    [[nodiscard]] constexpr real_type distance(vec const &Other) const noexcept {
        return (*this - Other).length();
    }

    /**
     * @brief 到另一向量距离的平方(避免 sqrt, 比较距离时优先使用)
     */
    [[nodiscard]] constexpr value_type distanceSquared(vec const &Other) const noexcept {
        return (*this - Other).calLengthSquared();
    }

    /**
     * @brief 返回归一化副本
     * @param Fallback 长度过小时(退化向量)返回的回退值; 默认零向量
     * @return 单位向量; 退化时返回 Fallback
     * @note 判据 calLengthSquared <= Epsilon^2(长度 ~1.19e-7); 乘倒数而非逐分量除法
     */
    [[nodiscard]] constexpr vec normalized(vec const &Fallback = vec{}) const noexcept
        requires std::floating_point<value_type> {
        real_type const LengthSquared = static_cast<real_type>(calLengthSquared());
        if (LengthSquared <= static_cast<real_type>(EpsilonSquared)) {
            return Fallback;
        }
        return *this * static_cast<value_type>(real_type{1} / std::sqrt(LengthSquared));
    }

    /**
     * @brief 原地归一化
     * @return *this; 退化时保持原值
     */
    constexpr vec &normalize() noexcept
        requires std::floating_point<value_type> {
        real_type const LengthSquared = static_cast<real_type>(calLengthSquared());
        if (LengthSquared > static_cast<real_type>(EpsilonSquared)) {
            *this *= static_cast<value_type>(real_type{1} / std::sqrt(LengthSquared));
        }
        return *this;
    }

    /**
     * @brief 返回归一化副本(快速近似: 倒数平方根近似)
     * @param Fallback 退化时返回的回退值; 默认零向量
     * @note 相对误差: NEON 硬件路径 < 1e-6, 标量路径 < 5e-4(见 MathFast.hpp)。
     *       适用场景: 除法延迟主导的标量路径(如 x86)或允许末位误差的热路径;
     *       可被编译器向量化的批量归一化在 Apple Silicon 上精确版可能更快, 以基准为准
     */
    [[nodiscard]] vec normalizedFast(vec const &Fallback = vec{}) const noexcept
        requires std::floating_point<value_type> {
        real_type const LengthSquared = static_cast<real_type>(calLengthSquared());
        if (LengthSquared <= static_cast<real_type>(EpsilonSquared)) {
            return Fallback;
        }
        return *this * static_cast<value_type>(calFastInverseSqrt(static_cast<f32>(LengthSquared)));
    }

    /**
     * @brief 原地归一化(快速近似); 退化时保持原值
     */
    vec &normalizeFast() noexcept
        requires std::floating_point<value_type> {
        real_type const LengthSquared = static_cast<real_type>(calLengthSquared());
        if (LengthSquared > static_cast<real_type>(EpsilonSquared)) {
            *this *= static_cast<value_type>(calFastInverseSqrt(static_cast<f32>(LengthSquared)));
        }
        return *this;
    }

    /**
     * @brief 线性插值: (1-T)*this + T*Other
     */
    [[nodiscard]] constexpr vec lerp(vec const &Other, real_type T) const noexcept
        requires std::floating_point<value_type> {
        return *this * static_cast<value_type>(real_type{1} - T) + Other * static_cast<value_type>(T);
    }

    /**
     * @brief 向目标移动: 以不超过 MaxDelta 的步长朝 Target 前进
     * @return 距离不超过 MaxDelta 时返回 Target 本身
     */
    [[nodiscard]] constexpr vec moveTowards(vec const &Target, real_type MaxDelta) const noexcept
        requires std::floating_point<value_type> {
        vec const    Delta    = Target - *this;
        real_type const Distance = Delta.length();
        if (Distance <= MaxDelta || Distance <= static_cast<real_type>(Epsilon)) {
            return Target;
        }
        return *this + Delta * static_cast<value_type>(MaxDelta / Distance);
    }

    /**
     * @brief 关于法线反射(法线应为单位向量)
     * @param Normal 单位法线
     * @return 反射后的向量
     */
    [[nodiscard]] constexpr vec reflection(vec const &Normal) const noexcept
        requires std::floating_point<value_type> {
        return *this - Normal * static_cast<value_type>(real_type{2} * static_cast<real_type>(dot(Normal)));
    }

    /**
     * @brief 折射(Snell 定律)
     * @param Normal 单位法线(指向入射介质一侧)
     * @param Eta 入射介质折射率 / 出射介质折射率
     * @return 折射向量; 全反射时返回零向量
     */
    [[nodiscard]] constexpr vec refract(vec const &Normal, real_type Eta) const noexcept
        requires std::floating_point<value_type> {
        real_type const CosTheta = std::min(static_cast<real_type>(dot(Normal)), real_type{1});
        real_type const K        = real_type{1} - Eta * Eta * (real_type{1} - CosTheta * CosTheta);
        if (K < real_type{}) {
            return vec{}; // 全反射
        }
        return *this * static_cast<value_type>(Eta)
               - Normal * static_cast<value_type>(Eta * CosTheta + std::sqrt(K));
    }

    /**
     * @brief 投影到另一向量上
     * @param On 投影目标(退化时返回零向量)
     */
    [[nodiscard]] constexpr vec project(vec const &On) const noexcept
        requires std::floating_point<value_type> {
        real_type const Denominator = static_cast<real_type>(On.calLengthSquared());
        if (Denominator <= static_cast<real_type>(EpsilonSquared)) {
            return vec{};
        }
        return On * static_cast<value_type>(static_cast<real_type>(dot(On)) / Denominator);
    }

    /**
     * @brief 投影到法线定义的平面上(法线应为单位向量)
     */
    [[nodiscard]] constexpr vec projectOnPlane(vec const &Normal) const noexcept
        requires std::floating_point<value_type> {
        return *this - project(Normal);
    }

    /**
     * @brief 各分量之和
     */
    [[nodiscard]] constexpr value_type sum() const noexcept {
        value_type Result{};
        for (value_type const Component: Coordinates) {
            Result += Component;
        }
        return Result;
    }

    /**
     * @brief 最小分量值
     */
    [[nodiscard]] constexpr value_type minComponent() const noexcept {
        value_type Result = Coordinates[0];
        for (size_type Index = 1; Index < Dimensions; ++Index) {
            Result = (std::min)(Result, Coordinates[Index]);
        }
        return Result;
    }

    /**
     * @brief 最大分量值
     */
    [[nodiscard]] constexpr value_type maxComponent() const noexcept {
        value_type Result = Coordinates[0];
        for (size_type Index = 1; Index < Dimensions; ++Index) {
            Result = (std::max)(Result, Coordinates[Index]);
        }
        return Result;
    }

    /**
     * @brief 转换为元组
     */
    [[nodiscard]] constexpr auto asTuple() const noexcept {
        return std::apply([](auto const &... Components) {
                              return std::make_tuple(Components...);
                          },
                          Coordinates);
    }

    /**
     * @brief 格式化为 "(x, y, ...)" 字符串(shortest round-trip 格式, 调试/日志)
     */
    [[nodiscard]] std::string toString() const {
        std::string Result;
        Result.reserve(Dimensions * 8 + 4);
        Result += '(';
        char Buffer[64];
        for (size_type Index = 0; Index < Dimensions; ++Index) {
            auto const [Ptr, Ec] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Coordinates[Index]);
            Result.append(Buffer, static_cast<usize>(Ptr - Buffer));
            if (Index + 1 < Dimensions) {
                Result += ", ";
            }
        }
        Result += ')';
        return Result;
    }

    /**
     * @brief 点积(自由函数形式)
     */
    [[nodiscard]] static constexpr value_type dot(vec const &Left, vec const &Right) noexcept {
        return Left.dot(Right);
    }

    /**
     * @brief 三维叉积
     */
    [[nodiscard]] static constexpr vec cross(vec const &Left, vec const &Right) noexcept
        requires (Dimensions == 3) {
        return vec{
            Left[1] * Right[2] - Left[2] * Right[1],
            Left[2] * Right[0] - Left[0] * Right[2],
            Left[0] * Right[1] - Left[1] * Right[0],
        };
    }

    /**
     * @brief 二维叉积(返回标量 z 分量)
     */
    [[nodiscard]] static constexpr value_type cross(vec const &Left, vec const &Right) noexcept
        requires (Dimensions == 2) {
        return Left[0] * Right[1] - Left[1] * Right[0];
    }
};

template<arithmetic First, arithmetic... Rest>
vec(First, Rest...) -> vec<std::common_type_t<First, Rest...>, 1 + sizeof...(Rest)>;

template<arithmetic Ty, usize Dimensions>
vec(std::array<Ty, Dimensions> const &) -> vec<Ty, Dimensions>;

template<arithmetic Ty, usize Dimensions>
vec(Ty const (&)[Dimensions]) -> vec<Ty, Dimensions>;

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr bool operator==(vec<Ty, Dimensions> const &Left, vec<Ty, Dimensions> const &Right) noexcept {
    return Left.Coordinates == Right.Coordinates;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator+(vec<Ty, Dimensions> Left, vec<Ty, Dimensions> const &Right) noexcept {
    return Left += Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator-(vec<Ty, Dimensions> Left, vec<Ty, Dimensions> const &Right) noexcept {
    return Left -= Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator*(vec<Ty, Dimensions> Left, vec<Ty, Dimensions> const &Right) noexcept {
    return Left *= Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator/(vec<Ty, Dimensions> Left, vec<Ty, Dimensions> const &Right) noexcept {
    return Left /= Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator+(vec<Ty, Dimensions> Left, Ty Right) noexcept {
    return Left += Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator+(Ty Left, vec<Ty, Dimensions> Right) noexcept {
    return Right += Left;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator-(vec<Ty, Dimensions> Left, Ty Right) noexcept {
    return Left -= Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator-(Ty Left, vec<Ty, Dimensions> Right) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Right[Index] = Left - Right[Index];
    }
    return Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator*(vec<Ty, Dimensions> Left, Ty Right) noexcept {
    return Left *= Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator*(Ty Left, vec<Ty, Dimensions> Right) noexcept {
    return Right *= Left;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator/(vec<Ty, Dimensions> Left, Ty Right) noexcept {
    return Left /= Right;
}

template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> operator/(Ty Left, vec<Ty, Dimensions> Right) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Right[Index] = Left / Right[Index];
    }
    return Right;
}

// ===========================================================================
// 逐分量自由函数(避免与静态工厂 min()/max() 混淆, 取名 componentMin/Max)
// ===========================================================================

/**
 * @brief 两个向量的逐分量最小值
 */
template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> componentMin(
    vec<Ty, Dimensions> const &Left,
    vec<Ty, Dimensions> const &Right) noexcept {
    vec<Ty, Dimensions> Result{};
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Result[Index] = (std::min)(Left[Index], Right[Index]);
    }
    return Result;
}

/**
 * @brief 两个向量的逐分量最大值
 */
template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> componentMax(
    vec<Ty, Dimensions> const &Left,
    vec<Ty, Dimensions> const &Right) noexcept {
    vec<Ty, Dimensions> Result{};
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Result[Index] = (std::max)(Left[Index], Right[Index]);
    }
    return Result;
}

/**
 * @brief 逐分量绝对值
 */
template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> abs(vec<Ty, Dimensions> Value) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        if constexpr (std::unsigned_integral<Ty>) {
            // 无符号本身非负, 无需处理
        }
        else {
            Value[Index] = Value[Index] < Ty{} ? -Value[Index] : Value[Index];
        }
    }
    return Value;
}

/**
 * @brief 逐分量向下取整(仅浮点向量)
 */
template<std::floating_point Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> floor(vec<Ty, Dimensions> Value) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::floor(Value[Index]);
    }
    return Value;
}

/**
 * @brief 逐分量向上取整(仅浮点向量)
 */
template<std::floating_point Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> ceil(vec<Ty, Dimensions> Value) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::ceil(Value[Index]);
    }
    return Value;
}

/**
 * @brief 逐分量四舍五入(仅浮点向量)
 */
template<std::floating_point Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> round(vec<Ty, Dimensions> Value) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::round(Value[Index]);
    }
    return Value;
}

/**
 * @brief 逐分量钳位(标量上下界)
 */
template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> clamp(
    vec<Ty, Dimensions> Value,
    Ty                     MinValue,
    Ty                     MaxValue) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::clamp(Value[Index], MinValue, MaxValue);
    }
    return Value;
}

/**
 * @brief 逐分量钳位(向量上下界)
 */
template<arithmetic Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> clamp(
    vec<Ty, Dimensions>        Value,
    vec<Ty, Dimensions> const &MinValue,
    vec<Ty, Dimensions> const &MaxValue) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        Value[Index] = std::clamp(Value[Index], MinValue[Index], MaxValue[Index]);
    }
    return Value;
}

/**
 * @brief 向量线性插值
 */
template<std::floating_point Ty, usize Dimensions>
[[nodiscard]] constexpr vec<Ty, Dimensions> lerp(
    vec<Ty, Dimensions> const &Left,
    vec<Ty, Dimensions> const &Right,
    Ty                            T) noexcept {
    return Left.lerp(Right, T);
}

/**
 * @brief 浮点向量的近似相等(逐分量相对+绝对混合判据, 与标量版一致)
 */
template<std::floating_point Ty, usize Dimensions>
[[nodiscard]] constexpr bool isNearlyEqual(
    vec<Ty, Dimensions> const &Left,
    vec<Ty, Dimensions> const &Right,
    Ty                            Tolerance = static_cast<Ty>(Tiny)) noexcept {
    for (usize Index = 0; Index < Dimensions; ++Index) {
        if (!isNearlyEqual(Left[Index], Right[Index], Tolerance)) {
            return false;
        }
    }
    return true;
}

/**
 * @brief 两个向量之间的夹角(弧度, [0, π])
 * @param Left 左向量
 * @param Right 右向量
 * @return 夹角; 任一向量退化时返回 0
 */
template<std::floating_point Ty, usize Dimensions>
[[nodiscard]] Ty angleBetween(
    vec<Ty, Dimensions> const &Left,
    vec<Ty, Dimensions> const &Right) noexcept {
    Ty const LengthSquaredProduct = Left.calLengthSquared() * Right.calLengthSquared();
    if (LengthSquaredProduct <= static_cast<Ty>(EpsilonSquared)) {
        return Ty{};
    }
    Ty const CosAngle = std::clamp(
                                   static_cast<Ty>(Left.dot(Right)) / std::sqrt(LengthSquaredProduct),
                                   Ty{-1},
                                   Ty{1});
    return std::acos(CosAngle);
}


using vec1f = vec<f32, 1>;
using vec2f = vec<f32, 2>;
using vec3f = vec<f32, 3>;
using vec4f = vec<f32, 4>;
using vec1i = vec<i32, 1>;
using vec2i = vec<i32, 2>;
using vec3i = vec<i32, 3>;
using vec4i = vec<i32, 4>;
using vec1u = vec<u32, 1>;
using vec2u = vec<u32, 2>;
using vec3u = vec<u32, 3>;
using vec4u = vec<u32, 4>;
using vec1d = vec<f64, 1>;
using vec2d = vec<f64, 2>;
using vec3d = vec<f64, 3>;
using vec4d = vec<f64, 4>;

/**
 * @brief 判断两个三维向量是否近似平行(缩放不变)
 * @param Left 左向量
 * @param Right 右向量
 * @param Tolerance 相对容差(角度判据); 默认 Tiny
 * @note 判据 |cross|^2 <= Tolerance^2 * |Left|^2 * |Right|^2(平方形式, 免 sqrt);
 *       任一向量退化(近零)时返回 false
 */
[[nodiscard]] inline bool isParallel(vec3f const &Left, vec3f const &Right, f32 Tolerance = Tiny) noexcept {
    f32 const LeftLengthSquared  = Left.calLengthSquared();
    f32 const RightLengthSquared = Right.calLengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    return vec3f::cross(Left, Right).calLengthSquared()
           <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

/**
 * @brief 判断两个二维向量是否近似平行(缩放不变)
 * @note 退化(近零)向量返回 false
 */
[[nodiscard]] inline bool isParallel(vec2f const &Left, vec2f const &Right, f32 Tolerance = Tiny) noexcept {
    f32 const LeftLengthSquared  = Left.calLengthSquared();
    f32 const RightLengthSquared = Right.calLengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    f32 const Cross = vec2f::cross(Left, Right);
    return Cross * Cross <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

/**
 * @brief 判断两个三维向量是否近似垂直(缩放不变)
 * @note 判据 |dot|^2 <= Tolerance^2 * |Left|^2 * |Right|^2; 退化向量返回 false
 */
[[nodiscard]] inline bool isVertical(vec3f const &Left, vec3f const &Right, f32 Tolerance = Tiny) noexcept {
    f32 const LeftLengthSquared  = Left.calLengthSquared();
    f32 const RightLengthSquared = Right.calLengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    f32 const Dot = Left.dot(Right);
    return Dot * Dot <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}

/**
 * @brief 判断两个二维向量是否近似垂直(缩放不变)
 * @note 退化向量返回 false
 */
[[nodiscard]] inline bool isVertical(vec2f const &Left, vec2f const &Right, f32 Tolerance = Tiny) noexcept {
    f32 const LeftLengthSquared  = Left.calLengthSquared();
    f32 const RightLengthSquared = Right.calLengthSquared();
    if (LeftLengthSquared <= EpsilonSquared || RightLengthSquared <= EpsilonSquared) {
        return false;
    }
    f32 const Dot = Left.dot(Right);
    return Dot * Dot <= Tolerance * Tolerance * LeftLengthSquared * RightLengthSquared;
}
} // namespace foundation

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <foundation/math/common.hpp>
#include <foundation/math/vec.hpp>
#include <foundation/math/simd.hpp>

namespace pebble::foundation{
/**
 * @brief 行优先存储的定长矩阵
 * @tparam Ty 元素类型(整型或浮点型)
 * @tparam Rows 行数, 至少为 1
 * @tparam Columns 列数, 默认等于行数(方阵), 至少为 1
 * @note 存储为 std::array<std::array<Ty, Columns>, Rows>, 行优先;
 *       operator[] 返回整行, 不进行越界检查(性能优先)
 */
template<arithmetic Ty, usize Rows, usize Columns = Rows>
struct matrix {
    static_assert(Rows > 0 && Columns > 0, "A matrix must have at least one row and one column.");

    using value_type   = Ty;
    using row_type     = std::array<value_type, Columns>;
    using storage_type = std::array<row_type, Rows>;

    static constexpr usize rows             = Rows;
    static constexpr usize columns          = Columns;
    static constexpr usize StorageAlignment = (sizeof(storage_type) % 16 == 0) ? 16 : alignof(storage_type);

    alignas(StorageAlignment) storage_type Elements{};

    [[nodiscard]] constexpr row_type &operator[](usize Row) noexcept {
        return Elements[Row];
    }

    [[nodiscard]] constexpr row_type const &operator[](usize Row) const noexcept {
        return Elements[Row];
    }

    /**
     * @brief 底层连续存储指针(行优先, Rows*Columns 个元素)
     */
    [[nodiscard]] constexpr value_type *data() noexcept {
        return Elements[0].data();
    }

    [[nodiscard]] constexpr value_type const *data() const noexcept {
        return Elements[0].data();
    }

    /**
     * @brief 零矩阵
     */
    [[nodiscard]] static constexpr matrix zero() noexcept {
        return matrix{};
    }

    /**
     * @brief 全 1 矩阵
     */
    [[nodiscard]] static constexpr matrix one() noexcept {
        matrix Result{};
        for (row_type &Row: Result.Elements) {
            Row.fill(value_type{1});
        }
        return Result;
    }

    /**
     * @brief 单位矩阵(仅方阵可用)
     */
    [[nodiscard]] static constexpr matrix identity() noexcept
        requires (Rows == Columns) {
        matrix Result{};
        for (usize Index = 0; Index < Rows; ++Index) {
            Result.Elements[Index][Index] = value_type{1};
        }
        return Result;
    }

    constexpr matrix &operator+=(matrix const &Other) noexcept {
        for (usize Row = 0; Row < Rows; ++Row) {
            for (usize Column = 0; Column < Columns; ++Column) {
                Elements[Row][Column] += Other.Elements[Row][Column];
            }
        }
        return *this;
    }

    constexpr matrix &operator-=(matrix const &Other) noexcept {
        for (usize Row = 0; Row < Rows; ++Row) {
            for (usize Column = 0; Column < Columns; ++Column) {
                Elements[Row][Column] -= Other.Elements[Row][Column];
            }
        }
        return *this;
    }

    constexpr matrix &operator*=(value_type Scalar) noexcept {
        for (row_type &Row: Elements) {
            for (value_type &Value: Row) {
                Value *= Scalar;
            }
        }
        return *this;
    }

    constexpr matrix &operator/=(value_type Scalar) noexcept {
        for (row_type &Row: Elements) {
            for (value_type &Value: Row) {
                Value /= Scalar;
            }
        }
        return *this;
    }

    /**
     * @brief 方阵原地乘方阵: *this = *this * Other
     */
    constexpr matrix &operator*=(matrix const &Other) noexcept
        requires (Rows == Columns) {
        *this = multiply(*this, Other);
        return *this;
    }

    /**
     * @brief 转置(支持非方阵, 返回行列互换的新矩阵)
     */
    [[nodiscard]] constexpr matrix<Ty, Columns, Rows> transpose() const noexcept {
        matrix<Ty, Columns, Rows> Result{};
        if constexpr (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
            if (!std::is_constant_evaluated() && simd::Enabled) {
                simd::transposeMat4(data(), Result.data());
                return Result;
            }
        }
        for (usize Row = 0; Row < Rows; ++Row) {
            for (usize Column = 0; Column < Columns; ++Column) {
                Result.Elements[Column][Row] = Elements[Row][Column];
            }
        }
        return Result;
    }

    /**
     * @brief 写出列主序数组(GPU std140 上传用)
     * @param Out 长度 Rows*Columns 的输出数组, 按列填充
     */
    constexpr void toColumnMajorArray(value_type (&Out)[Rows * Columns]) const noexcept {
        for (usize Column = 0; Column < Columns; ++Column) {
            for (usize Row = 0; Row < Rows; ++Row) {
                Out[Column * Rows + Row] = Elements[Row][Column];
            }
        }
    }

    // ========================================================================
    // 行列式与逆(方阵 2/3/4)
    // ========================================================================

    /**
     * @brief 行列式(2x2 / 3x3 / 4x4 方阵)
     */
    [[nodiscard]] constexpr value_type determinant() const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4)) {
        if constexpr (Rows == 2) {
            return Elements[0][0] * Elements[1][1] - Elements[0][1] * Elements[1][0];
        }
        else if constexpr (Rows == 3) {
            return Elements[0][0] * (Elements[1][1] * Elements[2][2] - Elements[1][2] * Elements[2][1])
                   - Elements[0][1] * (Elements[1][0] * Elements[2][2] - Elements[1][2] * Elements[2][0])
                   + Elements[0][2] * (Elements[1][0] * Elements[2][1] - Elements[1][1] * Elements[2][0]);
        }
        else {
            // 按第一行余子式展开
            value_type Result{};
            for (usize Column = 0; Column < 4; ++Column) {
                matrix<Ty, 3, 3> Minor{};
                for (usize Row = 1; Row < 4; ++Row) {
                    usize OutColumn = 0;
                    for (usize Col = 0; Col < 4; ++Col) {
                        if (Col == Column) {
                            continue;
                        }
                        Minor[Row - 1][OutColumn++] = Elements[Row][Col];
                    }
                }
                value_type const Cofactor = Minor.determinant();
                Result                    += (Column % 2 == 0 ? Cofactor : -Cofactor) * Elements[0][Column];
            }
            return Result;
        }
    }

    /**
     * @brief 尝试求逆; 奇异矩阵返回 false 且 Out 保持原值
     * @param Out 输出矩阵
     * @return 可逆返回 true
     */
    [[nodiscard]] constexpr bool tryInverse(matrix &Out) const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4))
                 && std::floating_point<value_type> {
        value_type const Det = determinant();
        if (!(std::abs(Det) > static_cast<value_type>(Epsilon))) {
            return false;
        }
        Out = inverseUnchecked(Det);
        return true;
    }

    /**
     * @brief 求逆(假设可逆); 奇异矩阵结果未定义, 请先用 tryInverse 检查
     */
    [[nodiscard]] constexpr matrix inverse() const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4)) {
        return inverseUnchecked(determinant());
    }

    // ========================================================================
    // 仿射变换构造(4x4 f32)
    // ========================================================================

    /**
     * @brief 平移矩阵
     */
    [[nodiscard]] static matrix translation(vec3f const &Offset) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        matrix Result = identity();
        Result[0][3]  = Offset.x();
        Result[1][3]  = Offset.y();
        Result[2][3]  = Offset.z();
        return Result;
    }

    /**
     * @brief 缩放矩阵
     */
    [[nodiscard]] static matrix scaling(vec3f const &Scale) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        matrix Result = identity();
        Result[0][0]  = Scale.x();
        Result[1][1]  = Scale.y();
        Result[2][2]  = Scale.z();
        return Result;
    }

    /**
     * @brief 绕 X 轴旋转矩阵(右手系)
     */
    [[nodiscard]] static matrix rotationX(f32 Radians) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        f32 const Sin    = std::sin(Radians);
        f32 const Cos    = std::cos(Radians);
        matrix    Result = identity();
        Result[1][1]     = Cos;
        Result[1][2]     = -Sin;
        Result[2][1]     = Sin;
        Result[2][2]     = Cos;
        return Result;
    }

    /**
     * @brief 绕 Y 轴旋转矩阵(右手系)
     */
    [[nodiscard]] static matrix rotationY(f32 Radians) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        f32 const Sin    = std::sin(Radians);
        f32 const Cos    = std::cos(Radians);
        matrix    Result = identity();
        Result[0][0]     = Cos;
        Result[0][2]     = Sin;
        Result[2][0]     = -Sin;
        Result[2][2]     = Cos;
        return Result;
    }

    /**
     * @brief 绕 Z 轴旋转矩阵(右手系)
     */
    [[nodiscard]] static matrix rotationZ(f32 Radians) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        f32 const Sin    = std::sin(Radians);
        f32 const Cos    = std::cos(Radians);
        matrix    Result = identity();
        Result[0][0]     = Cos;
        Result[0][1]     = -Sin;
        Result[1][0]     = Sin;
        Result[1][1]     = Cos;
        return Result;
    }

    /**
     * @brief 透视投影矩阵(右手系, 摄像机看向 -Z, 深度 0..1)
     * @param FovYRadians 垂直视场角(弧度)
     * @param Aspect 宽高比 (width / height)
     * @param Near 近裁剪面(> 0)
     * @param Far 远裁剪面(> Near)
     * @note 推导: z_c = F·z/(N-F) + NF/(N-F), w_c = -z; z=-N → 0, z=-F → 1
     */
    [[nodiscard]] static matrix perspective(f32 FovYRadians, f32 Aspect, f32 Near, f32 Far) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        f32 const TanHalfFov = std::tan(FovYRadians * 0.5f);
        matrix    Result{};
        Result[0][0] = 1.0f / (Aspect * TanHalfFov);
        Result[1][1] = 1.0f / TanHalfFov;
        Result[2][2] = Far / (Near - Far);
        Result[2][3] = Near * Far / (Near - Far);
        Result[3][2] = -1.0f;
        return Result;
    }

    /**
     * @brief 反向 Z 透视投影(深度 1..0, 远平面精度极大改善, 现代引擎推荐)
     * @note Far 传 Infinity 即无限远平面版本; z_c = N·z/(F-N) + NF/(F-N), w_c = -z
     */
    [[nodiscard]] static matrix perspectiveReversedZ(f32 FovYRadians, f32 Aspect, f32 Near, f32 Far) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        f32 const TanHalfFov = std::tan(FovYRadians * 0.5f);
        matrix    Result{};
        Result[0][0] = 1.0f / (Aspect * TanHalfFov);
        Result[1][1] = 1.0f / TanHalfFov;
        Result[2][2] = Far == Infinity<f32> ? 0.0f : Near / (Far - Near);
        Result[2][3] = Far == Infinity<f32> ? Near : Near * Far / (Far - Near);
        Result[3][2] = -1.0f;
        return Result;
    }

    /**
     * @brief 正交投影矩阵(右手系, 深度 0..1; Near/Far 为 -Z 方向的正距离)
     * @note z_ndc = (-z - Near) / (Far - Near), 与透视投影一致
     */
    [[nodiscard]] static matrix ortho(f32 Left, f32 Right, f32 Bottom, f32 Top, f32 Near, f32 Far) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        matrix Result{};
        Result[0][0] = 2.0f / (Right - Left);
        Result[1][1] = 2.0f / (Top - Bottom);
        Result[2][2] = -1.0f / (Far - Near);
        Result[3][3] = 1.0f;
        Result[0][3] = -(Right + Left) / (Right - Left);
        Result[1][3] = -(Top + Bottom) / (Top - Bottom);
        Result[2][3] = -Near / (Far - Near);
        return Result;
    }

    /**
     * @brief 视图矩阵(右手系, 列向量约定): 把世界坐标变换到摄像机空间
     * @param Eye 摄像机位置
     * @param Center 注视目标
     * @param Up 世界上方向(不必单位化)
     */
    [[nodiscard]] static matrix lookAt(vec3f const &Eye, vec3f const &Center, vec3f const &Up) noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        vec3f const Forward = (Center - Eye).normalized();
        vec3f const Side    = vec3f::cross(Forward, Up).normalized(vec3f(1.0f, 0.0f, 0.0f));
        vec3f const UpAxis  = vec3f::cross(Side, Forward);

        matrix Result = identity();
        Result[0][0]  = Side.x();
        Result[0][1]  = Side.y();
        Result[0][2]  = Side.z();
        Result[1][0]  = UpAxis.x();
        Result[1][1]  = UpAxis.y();
        Result[1][2]  = UpAxis.z();
        Result[2][0]  = -Forward.x();
        Result[2][1]  = -Forward.y();
        Result[2][2]  = -Forward.z();
        Result[0][3]  = -Side.dot(Eye);
        Result[1][3]  = -UpAxis.dot(Eye);
        Result[2][3]  = Forward.dot(Eye);
        return Result;
    }

    /**
     * @brief 变换点(仿射, w=1): 含平移
     */
    [[nodiscard]] constexpr vec3f transformPoint(vec3f const &Point) const noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        vec4f const Result = *this * vec4f(Point.x(), Point.y(), Point.z(), 1.0f);
        return vec3f(Result.x(), Result.y(), Result.z());
    }

    /**
     * @brief 变换方向(w=0): 不含平移
     */
    [[nodiscard]] constexpr vec3f transformDirection(vec3f const &Direction) const noexcept
        requires (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        vec4f const Result = *this * vec4f(Direction.x(), Direction.y(), Direction.z(), 0.0f);
        return vec3f(Result.x(), Result.y(), Result.z());
    }

private:
    /**
     * @brief 由已知行列式求逆(伴随矩阵法); 内部辅助
     */
    [[nodiscard]] constexpr matrix inverseUnchecked(value_type Det) const noexcept
        requires (Rows == Columns && (Rows == 2 || Rows == 3 || Rows == 4)) {
        matrix Result{};
        if constexpr (Rows == 2) {
            Result[0][0] = Elements[1][1] / Det;
            Result[0][1] = -Elements[0][1] / Det;
            Result[1][0] = -Elements[1][0] / Det;
            Result[1][1] = Elements[0][0] / Det;
        }
        else if constexpr (Rows == 3) {
            Result[0][0] = (Elements[1][1] * Elements[2][2] - Elements[1][2] * Elements[2][1]) / Det;
            Result[0][1] = (Elements[0][2] * Elements[2][1] - Elements[0][1] * Elements[2][2]) / Det;
            Result[0][2] = (Elements[0][1] * Elements[1][2] - Elements[0][2] * Elements[1][1]) / Det;
            Result[1][0] = (Elements[1][2] * Elements[2][0] - Elements[1][0] * Elements[2][2]) / Det;
            Result[1][1] = (Elements[0][0] * Elements[2][2] - Elements[0][2] * Elements[2][0]) / Det;
            Result[1][2] = (Elements[0][2] * Elements[1][0] - Elements[0][0] * Elements[1][2]) / Det;
            Result[2][0] = (Elements[1][0] * Elements[2][1] - Elements[1][1] * Elements[2][0]) / Det;
            Result[2][1] = (Elements[0][1] * Elements[2][0] - Elements[0][0] * Elements[2][1]) / Det;
            Result[2][2] = (Elements[0][0] * Elements[1][1] - Elements[0][1] * Elements[1][0]) / Det;
        }
        else {
            // 4x4: 16 个 3x3 余子式
            auto Cofactor = [this](usize SkipRow, usize SkipColumn) -> value_type {
                matrix<Ty, 3, 3> Minor{};
                usize            OutRow = 0;
                for (usize Row = 0; Row < 4; ++Row) {
                    if (Row == SkipRow) {
                        continue;
                    }
                    usize OutColumn = 0;
                    for (usize Column = 0; Column < 4; ++Column) {
                        if (Column == SkipColumn) {
                            continue;
                        }
                        Minor[OutRow][OutColumn++] = Elements[Row][Column];
                    }
                    ++OutRow;
                }
                return Minor.determinant();
            };
            for (usize Row = 0; Row < 4; ++Row) {
                for (usize Column = 0; Column < 4; ++Column) {
                    value_type const C  = Cofactor(Column, Row); // 转置位置
                    Result[Row][Column] = ((Row + Column) % 2 == 0 ? C : -C) / Det;
                }
            }
        }
        return Result;
    }
};

template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr bool operator==(matrix<Ty, Rows, Columns> const &Left, matrix<Ty, Rows, Columns> const &Right) noexcept {
    return Left.Elements == Right.Elements;
}

template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> operator+(
    matrix<Ty, Rows, Columns>        Left,
    matrix<Ty, Rows, Columns> const &Right) noexcept {
    return Left += Right;
}

template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> operator-(
    matrix<Ty, Rows, Columns>        Left,
    matrix<Ty, Rows, Columns> const &Right) noexcept {
    return Left -= Right;
}

template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> operator*(
    matrix<Ty, Rows, Columns> Left,
    Ty                        Scalar) noexcept {
    return Left *= Scalar;
}

template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> operator*(
    Ty                        Scalar,
    matrix<Ty, Rows, Columns> Right) noexcept {
    return Right *= Scalar;
}

template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> operator/(
    matrix<Ty, Rows, Columns> Left,
    Ty                        Scalar) noexcept {
    return Left /= Scalar;
}

/**
 * @brief 矩阵乘法: (Rows x Middle) * (Middle x Columns) -> (Rows x Columns)
 * @note 内维循环变量用 K(不遮蔽模板参数 Middle); 4x4 f32 运行时走 SIMD 快速路径,
 *       常量求值走标量循环(语义一致, FMA 收缩可能带来末位 ULP 差异)
 */
template<arithmetic Ty, usize Rows, usize Middle, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> multiply(
    matrix<Ty, Rows, Middle> const &   Left,
    matrix<Ty, Middle, Columns> const &Right) noexcept {
    matrix<Ty, Rows, Columns> Result{};
    if constexpr (Rows == 4 && Middle == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        if (!std::is_constant_evaluated() && simd::Enabled) {
            simd::multiplyMat4(Left.data(), Right.data(), Result.data());
            return Result;
        }
    }
    for (usize Row = 0; Row < Rows; ++Row) {
        for (usize K = 0; K < Middle; ++K) {
            for (usize Column = 0; Column < Columns; ++Column) {
                // 左矩阵第 Row 行 × 右矩阵第 Column 列, 内维 K 累加
                Result.Elements[Row][Column] += Left.Elements[Row][K] * Right.Elements[K][Column];
            }
        }
    }
    return Result;
}

template<arithmetic Ty, usize Rows, usize Middle, usize Columns>
[[nodiscard]] constexpr matrix<Ty, Rows, Columns> operator*(
    matrix<Ty, Rows, Middle> const &   Left,
    matrix<Ty, Middle, Columns> const &Right) noexcept {
    return multiply(Left, Right);
}

/**
 * @brief 矩阵乘列向量: (Rows x Columns) * vec<Columns> -> vec<Rows>
 * @note 4x4 f32 运行时走 SIMD 快速路径
 */
template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr vec<Ty, Rows> operator*(
    matrix<Ty, Rows, Columns> const &Left,
    vec<Ty, Columns> const &         Right) noexcept {
    vec<Ty, Rows> Result{};
    if constexpr (Rows == 4 && Columns == 4 && std::same_as<Ty, f32>) {
        if (!std::is_constant_evaluated() && simd::Enabled) {
            simd::multiplyMat4Vec4(Left.data(), Right.data(), Result.data());
            return Result;
        }
    }
    for (usize Row = 0; Row < Rows; ++Row) {
        for (usize Column = 0; Column < Columns; ++Column) {
            Result[Row] += Left.Elements[Row][Column] * Right[Column];
        }
    }
    return Result;
}

/**
 * @brief 行向量乘矩阵: vec<Rows> * (Rows x Columns) -> vec<Columns>
 */
template<arithmetic Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr vec<Ty, Columns> operator*(
    vec<Ty, Rows> const &            Left,
    matrix<Ty, Rows, Columns> const &Right) noexcept {
    vec<Ty, Columns> Result{};
    for (usize Column = 0; Column < Columns; ++Column) {
        for (usize Row = 0; Row < Rows; ++Row) {
            Result[Column] += Left[Row] * Right.Elements[Row][Column];
        }
    }
    return Result;
}

using mat2i     = matrix<i32, 2>;
using mat2f     = matrix<f32, 2>;
using mat3i     = matrix<i32, 3>;
using mat3f     = matrix<f32, 3>;
using mat4i     = matrix<i32, 4>;
using mat4f     = matrix<f32, 4>;
using matrix4x4 = mat4f;

/**
 * @brief 浮点矩阵近似相等(逐元素相对+绝对混合判据, 与标量版一致)
 */
template<std::floating_point Ty, usize Rows, usize Columns>
[[nodiscard]] constexpr bool isNearlyEqual(
    matrix<Ty, Rows, Columns> const &Left,
    matrix<Ty, Rows, Columns> const &Right,
    Ty                               Tolerance = static_cast<Ty>(Tiny)) noexcept {
    for (usize Row = 0; Row < Rows; ++Row) {
        for (usize Column = 0; Column < Columns; ++Column) {
            if (!isNearlyEqual(Left[Row][Column], Right[Row][Column], Tolerance)) {
                return false;
            }
        }
    }
    return true;
}
} // namespace foundation


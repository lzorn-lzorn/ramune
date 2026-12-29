#pragma once

//
// calFast_math.hpp — 快速近似函数族(精度换取速度, 显式选择)
//
// 全部函数基于 Chebyshev 节点插值拟合的多项式(intermediate/math_coeff_fit.py),
// 系数经 float32 Horner 求值验证, 误差上界(实测, 定义域内稠密采样;
// 上限已计入 FMA 收缩带来的末位差异):
//   calFastSin / calFastCos         绝对误差 < 3.0e-7   (|x| <= π/2 折叠; 大输入精度随
//                                                  范围约减退化, 建议 |x| < 100)
//   calFastExp2                  相对误差 < 3.0e-7   (输入钳位到 [-126, 128], 越界
//                                                  分别返回 2^-126 / Inf)
//   calFastLog2                  绝对误差 < 1.0e-5   (输入须 > 0, 否则返回 NaN)
//   calFastSrgbEncode / Decode   绝对误差 < 2.0e-5   (输入须在 [0, 1], 越界未定义)
//   calFastInverseSqrt           相对误差 < 1.0e-6 (NEON 硬件路径) / < 5.0e-4 (标量路径)
//
// 性能提示: calFastSrgbEncode 走 log2/exp2 组合(约 30 次运算), 在 libm pow 高度
// 优化的平台(如 Apple Silicon)未必快于 std::pow, 其价值在于跨平台确定性与
// 规避个别平台(MSVC 等)较慢的 pow; 实际取舍以基准为准。
//
// 适用场景: 粒子 / 噪声 / 逐像素色调映射 / 图像与顶点数据批量转换等允许
// 末位不精确的热路径。需要精确结果(光照积分、物理、存档)时请用标准库
// 函数;本文件与 -fcalFast-math 无关, 所有取舍都是显式且可测试的。
//

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#include <foundation/common.hpp>
#include <foundation/math/common.hpp>
#if defined(__aarch64__) || defined(__ARM_NEON)
#  include <arm_neon.h>
#endif

namespace pebble::foundation{
/**
 * @brief 快速倒数平方根近似
 * @param Value 正浮点数
 * @return 1/sqrt(Value) 的近似值
 * @note 精度依平台: NEON 路径走硬件估计 + 牛顿迭代(相对误差 < 1e-6);
 *       标量路径走经典魔法数 + 2 次牛顿迭代(相对误差 < 5e-4)。
 *       目的: 避开除法和 sqrt 的延迟(ARM 上 fsqrt+fdiv 约为本函数数倍周期)
 */
[[nodiscard]] inline f32 calFastInverseSqrt(f32 Value) noexcept {
#if defined(__aarch64__)
    // 标量 frsqrte/frsqrts 指令: 全程标量寄存器, 不破坏流水线
    f32 Y = vrsqrtes_f32(Value);
    Y     = vrsqrtss_f32(Value, Y * Y) * Y; // y' = y*(3 - x*y^2)/2
    Y     = vrsqrtss_f32(Value, Y * Y) * Y;
    return Y;
#elif defined(__ARM_NEON)
    float32x2_t const V = vdup_n_f32(Value);
    float32x2_t       Y = vrsqrte_f32(V);
    // 牛顿迭代: y' = y * (3 - x*y^2) / 2, 两次
    Y                   = vmul_f32(Y, vrsqrts_f32(V, vmul_f32(Y, Y)));
    Y                   = vmul_f32(Y, vrsqrts_f32(V, vmul_f32(Y, Y)));
    return vget_lane_f32(Y, 0);
#else
    static_assert(std::numeric_limits<f32>::is_iec559, "calFastInverseSqrt requires IEEE-754 floats");
    f32 const Half = Value * 0.5f;
    u32       Bits = std::bit_cast<u32>(Value);
    Bits           = 0x5F3759DFu - (Bits >> 1);
    f32 Y          = std::bit_cast<f32>(Bits);
    Y              = Y * (1.5f - Half * Y * Y);
    Y              = Y * (1.5f - Half * Y * Y);
    return Y;
#endif
}

/**
 * @brief 快速平方根近似
 */
[[nodiscard]] inline f32 calFastSqrt(f32 Value) noexcept {
    return Value * calFastInverseSqrt(Value);
}

/**
 * @brief 快速正弦: sin(x) = x * P(x^2), 奇多项式, 输入先折叠到 [0, π/2]
 * @param Radians 弧度; 大输入精度随范围约减退化
 */
[[nodiscard]] inline f32 calFastSin(f32 Radians) noexcept {
    f32 X = std::fmod(Radians, TwoPi);
    if (X > Pi) {
        X -= TwoPi;
    }
    else if (X < -Pi) {
        X += TwoPi;
    }
    f32 Sign = 1.0f;
    if (X < 0.0f) {
        Sign = -1.0f;
        X    = -X;
    }
    if (X > HalfPi) {
        X = Pi - X;
    }
    f32 const     X2 = X * X;
    // sin(x) = x * P(x^2); 系数见文件头误差说明
    constexpr f32 C0 = 0.9999999999829181f;
    constexpr f32 C1 = -0.16666666616814657f;
    constexpr f32 C2 = 0.008333330974188098f;
    constexpr f32 C3 = -0.0001984086117770016f;
    constexpr f32 C4 = 2.7525269755400636e-06f;
    constexpr f32 C5 = -2.3889217069583187e-08f;
    f32           P  = C5;
    P                = P * X2 + C4;
    P                = P * X2 + C3;
    P                = P * X2 + C2;
    P                = P * X2 + C1;
    P                = P * X2 + C0;
    return Sign * X * P;
}

/**
 * @brief 快速余弦: cos(x) = sin(x + π/2)
 */
[[nodiscard]] inline f32 calFastCos(f32 Radians) noexcept {
    return calFastSin(Radians + HalfPi);
}

/**
 * @brief 快速 2^x: 整数部分位构造, 小数部分多项式
 * @param X 指数; 钳位到 [-126, 128], 越界分别返回 0 / Inf
 */
[[nodiscard]] inline f32 calFastExp2(f32 X) noexcept {
    X                      = std::clamp(X, -126.0f, 128.0f);
    f32 const     Rounded  = std::round(X);
    f32 const     Fraction = X - Rounded; // [-0.5, 0.5]
    constexpr f32 C0       = 1.000000075454897f;
    constexpr f32 C1       = 0.6931471880262271f;
    constexpr f32 C2       = 0.24022107485309693f;
    constexpr f32 C3       = 0.05550357114222616f;
    constexpr f32 C4       = 0.009676031918255125f;
    constexpr f32 C5       = 0.0013390863363380561f;
    f32           P        = C5;
    P                      = P * Fraction + C4;
    P                      = P * Fraction + C3;
    P                      = P * Fraction + C2;
    P                      = P * Fraction + C1;
    P                      = P * Fraction + C0;
    i32 const Exponent     = static_cast<i32>(Rounded);
    u32 const ScaleBits    = static_cast<u32>(Exponent + 127) << 23;
    return P * std::bit_cast<f32>(ScaleBits);
}

/**
 * @brief 快速 log2: 位分解出指数, 多项式拟合尾数段 [1, 2)
 * @param Value 正浮点数; 非正输入返回 NaN
 */
[[nodiscard]] inline f32 calFastLog2(f32 Value) noexcept {
    if (!(Value > 0.0f)) {
        return NaN;
    }
    u32 const     Bits         = std::bit_cast<u32>(Value);
    i32 const     Exponent     = static_cast<i32>((Bits >> 23) & 0xFFu) - 127;
    u32 const     MantissaBits = (Bits & 0x7FFFFFu) | 0x3F800000u;
    f32 const     Mantissa     = std::bit_cast<f32>(MantissaBits); // [1, 2)
    constexpr f32 C0           = -3.235854911110758f;
    constexpr f32 C1           = 7.086135972089794f;
    constexpr f32 C2           = -7.393883925484874f;
    constexpr f32 C3           = 5.665895266002615f;
    constexpr f32 C4           = -2.905906931414184f;
    constexpr f32 C5           = 0.9459083881062682f;
    constexpr f32 C6           = -0.17673384211955323f;
    constexpr f32 C7           = 0.014440352492101738f;
    f32           P            = C7;
    P                          = P * Mantissa + C6;
    P                          = P * Mantissa + C5;
    P                          = P * Mantissa + C4;
    P                          = P * Mantissa + C3;
    P                          = P * Mantissa + C2;
    P                          = P * Mantissa + C1;
    P                          = P * Mantissa + C0;
    return static_cast<f32>(Exponent) + P;
}

/**
 * @brief 快速线性 -> sRGB 编码(IEC 61966-2-1 近似)
 * @param Channel 线性通道值, 须在 [0, 1]
 * @note c^(1/2.4) = 2^((5/12)·log2(c)), 由 calFastLog2/calFastExp2 组合实现,
 *       外加标准式的 1.055x - 0.055 线性变换
 */
[[nodiscard]] inline f32 calFastSrgbEncode(f32 Channel) noexcept {
    if (Channel <= 0.0031308f) {
        return 12.92f * Channel;
    }
    return 1.055f * calFastExp2(0.4166666667f * calFastLog2(Channel)) - 0.055f;
}

/**
 * @brief 快速 sRGB -> 线性解码(多项式拟合 pow 分支)
 * @param Channel sRGB 编码通道值, 须在 [0, 1]
 */
[[nodiscard]] inline f32 calFastSrgbDecode(f32 Channel) noexcept {
    if (Channel <= 0.04045f) {
        return Channel / 12.92f;
    }
    constexpr f32 C0 = 0.0009311454392621488f;
    constexpr f32 C1 = 0.03263252974644208f;
    constexpr f32 C2 = 0.5158576897705541f;
    constexpr f32 C3 = 0.7008707547007499f;
    constexpr f32 C4 = -0.4062709498645979f;
    constexpr f32 C5 = 0.20313659601683753f;
    constexpr f32 C6 = -0.04716058174406616f;
    f32           P  = C6;
    P                = P * Channel + C5;
    P                = P * Channel + C4;
    P                = P * Channel + C3;
    P                = P * Channel + C2;
    P                = P * Channel + C1;
    P                = P * Channel + C0;
    return P;
}
} // namespace foundation

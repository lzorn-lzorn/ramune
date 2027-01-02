// frame.hpp —— 字节流帧协议: 定长帧头 + 变长载荷 + CRC32.
//
// 定位: 运行于 pipe / duplex_channel 等字节流之上的消息边界与完整性封装,
// 解决粘包/半包问题. 帧布局(16 字节头, 小端):
//   Magic(4B, 0x314C4250 = "PBL1") | Type(4B) | Length(4B) | Crc32(4B) | Payload
//
// 约定: recvFrame 仅支持阻塞流; 非阻塞流在中途遇 WouldBlock 会以
// 错误返回(帧状态不可恢复, 调用方应改用阻塞流承载帧协议).

#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <expected>
#include <span>
#include <utility>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/os/common.hpp>
#include <foundation/containers/dynamic_array.hpp>

namespace pebble::infra::platform {

/// 帧头魔数(字节序: 'P' 'B' 'L' '1' 的小端 u32).
inline constexpr u32 FrameMagic = 0x314C4250u;

/**
 * @brief 帧头(16 字节, 小端, 无填充).
 */
struct frame_header {
    u32 Magic{0};
    u32 Type{0};
    u32 Length{0}; ///< 载荷字节数
    u32 Crc32{0};  ///< 载荷 CRC32(反射多项式 0xEDB88320)
};

/**
 * @brief 完整帧.
 */
struct frame {
    u32 Type{0};
    foundation::dynamic_array<std::byte> Payload;
};

/**
 * @brief 字节流约束: 具备 expected<io_result, platform_error> 语义的
 *        read/write 接口(pipe 与 duplex_channel 均满足).
 */
template <typename StreamType>
concept byte_stream = requires(StreamType& Stream, std::span<std::byte> Buffer,
                               std::span<std::byte const> Data) {
    { Stream.read(Buffer) } -> std::same_as<std::expected<io_result, platform_error>>;
    { Stream.write(Data) } -> std::same_as<std::expected<io_result, platform_error>>;
};

/**
 * @brief 计算 CRC32(IEEE 802.3, 反射, 初始/终值全 1).
 */
inline u32 crc32(std::span<std::byte const> Data) noexcept;

namespace impl {

/**
 * @brief 循环写直至写尽或出错(内部助手, 不对外).
 */
template <byte_stream StreamType>
std::expected<void, platform_error> writeAll(StreamType& Stream,
                                             std::span<std::byte const> Data) {
    while (!Data.empty()) {
        auto Written = Stream.write(Data);
        if (!Written) {
            return std::unexpected(std::move(Written.error()));
        }
        if (Written->IsEof || Written->Transferred == 0) {
            return std::unexpected(platform_error{0, "写入中途对端已关闭"});
        }
        Data = Data.subspan(Written->Transferred);
    }
    return {};
}

/**
 * @brief 循环读直至读满或出错(内部助手, 不对外).
 */
template <byte_stream StreamType>
std::expected<void, platform_error> readAll(StreamType& Stream,
                                            std::span<std::byte> Buffer) {
    while (!Buffer.empty()) {
        auto Read = Stream.read(Buffer);
        if (!Read) {
            return std::unexpected(std::move(Read.error()));
        }
        if (Read->WouldBlock) {
            return std::unexpected(platform_error{0, "非阻塞流不支持帧协议中途重试"});
        }
        if (Read->IsEof || Read->Transferred == 0) {
            return std::unexpected(platform_error{0, "读取中途对端已关闭"});
        }
        Buffer = Buffer.subspan(Read->Transferred);
    }
    return {};
}

} // namespace impl

/**
 * @brief 发送一帧(帧头+载荷, 循环直至写尽).
 * @param Stream 字节流
 * @param Type 帧类型(调用方约定)
 * @param Payload 载荷
 * @return 成功返回 Type; 失败返回 platform_error
 */
template <byte_stream StreamType>
std::expected<u32, platform_error> sendFrame(StreamType& Stream, u32 Type,
                                             std::span<std::byte const> Payload) {
    frame_header const Header{FrameMagic, Type, static_cast<u32>(Payload.size()),
                              crc32(Payload)};
    auto const HeaderSpan = std::span<std::byte>(
        reinterpret_cast<std::byte*>(const_cast<frame_header*>(&Header)),
        sizeof(Header));
    auto Written = impl::writeAll(Stream, HeaderSpan);
    if (!Written) {
        return std::unexpected(std::move(Written.error()));
    }
    Written = impl::writeAll(Stream, Payload);
    if (!Written) {
        return std::unexpected(std::move(Written.error()));
    }
    return Type;
}

/**
 * @brief 接收一帧并校验魔数与 CRC.
 * @param Stream 字节流(须为阻塞流, 见文件头约定)
 * @param MaxPayloadBytes 载荷上限, 超出以错误拒绝
 * @return 完整帧; 失败返回 platform_error
 */
template <byte_stream StreamType>
std::expected<frame, platform_error> recvFrame(
    StreamType& Stream, u32 MaxPayloadBytes = 16u * 1024u * 1024u) {
    frame_header Header{};
    auto const HeaderSpan = std::span<std::byte>(
        reinterpret_cast<std::byte*>(&Header), sizeof(Header));
    auto Read = impl::readAll(Stream, HeaderSpan);
    if (!Read) {
        return std::unexpected(std::move(Read.error()));
    }
    if (Header.Magic != FrameMagic) {
        return std::unexpected(platform_error{0, "帧头魔数不匹配(协议不兼容?)"});
    }
    if (Header.Length > MaxPayloadBytes) {
        return std::unexpected(platform_error{0, "帧载荷超出上限"});
    }

    frame Result;
    Result.Type = Header.Type;
    Result.Payload.resize(Header.Length);
    Read = impl::readAll(Stream, std::span<std::byte>(
        Result.Payload.data(), Result.Payload.size()));
    if (!Read) {
        return std::unexpected(std::move(Read.error()));
    }
    if (crc32(std::span<std::byte const>(
            Result.Payload.data(), Result.Payload.size())) != Header.Crc32) {
        return std::unexpected(platform_error{0, "帧 CRC 校验失败"});
    }
    return Result;
}

// ---- CRC32 实现 -------------------------------------------------------------

namespace detail {

consteval std::array<u32, 256> makeCrc32Table() {
    std::array<u32, 256> Table{};
    for (u32 I = 0; I < 256; ++I) {
        u32 Value = I;
        for (u32 Bit = 0; Bit < 8; ++Bit) {
            Value = (Value & 1u) ? (0xEDB88320u ^ (Value >> 1)) : (Value >> 1);
        }
        Table[I] = Value;
    }
    return Table;
}

} // namespace detail

inline constexpr std::array<u32, 256> GCrc32Table = detail::makeCrc32Table();

inline u32 crc32(std::span<std::byte const> Data) noexcept {
    u32 Value = 0xFFFFFFFFu;
    for (std::byte const Byte : Data) {
        Value = GCrc32Table[(Value ^ std::to_integer<u32>(Byte)) & 0xFFu]
              ^ (Value >> 8);
    }
    return Value ^ 0xFFFFFFFFu;
}

} // namespace pebble::infra::platform

/*
该文件作用：

提供 UART 编解码共用的同步头、大端字段读取和已校验业务段的还原接口。
*/

#pragma once

#include "protocol/UartFrameCodec.h"

namespace uart_detail {

// 帧头标志位
constexpr std::uint8_t kHeader[] = {0xAA, 0x55};

// 从两个连续字节读取高字节在前的 16 位无符号整数。
//（输入：指向至少两个可读字节的指针；输出：按大端序读取的 16 位无符号整数。）
inline std::uint16_t read_be16(const std::uint8_t* bytes)
{
    return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
}

// 按最高字节在前的顺序读取四字节序列号。
//（输入：指向至少四个可读字节的指针；输出：还原后的 32 位无符号整数）
inline std::uint32_t read_be32(const std::uint8_t* bytes)
{
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           bytes[3];
}

// 将已经通过 CRC 校验的业务数据还原成 Message
//（输入：已通过 CRC 校验的业务消息字节及长度；输出：还原后的业务消息，字段非法时返回 std::nullopt。）
std::optional<message::Message> decode_business_message(const std::uint8_t* data, std::size_t size);

}  // namespace uart_detail

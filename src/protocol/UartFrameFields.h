#pragma once

#include "protocol/UartFrameCodec.h"

/*
该文件作用：一个公共辅助定义文件，主要供 UART 编码器和解码器共同使用
*/

namespace uart_detail {

// 帧头标志位
constexpr std::uint8_t kHeader[] = {0xAA, 0x55};

// 从两个连续字节读取高字节在前的 16 位无符号整数。
//（输入：指向至少两个可读字节的指针；输出：按大端序读取的 16 位无符号整数。）
inline std::uint16_t read_be16(const std::uint8_t* bytes)
{
    return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
}

// The frame decoder supplies a complete, CRC-checked business message.
// 将已经通过 CRC 校验的业务数据还原成 Message
//（输入：已通过 CRC 校验的业务消息字节及长度；输出：还原后的业务消息，字段非法时返回 std::nullopt。）
std::optional<message::Message> decode_business_message(const std::uint8_t* data, std::size_t size);

}  // namespace uart_detail

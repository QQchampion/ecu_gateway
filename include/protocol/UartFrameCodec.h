/*
该文件作用：
声明 UART 帧的长度限制、CRC-16/MODBUS 校验接口和业务消息编码接口。
*/

#pragma once

#include "message/MessageTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// UART 业务消息头长度：5 字节
constexpr std::size_t kUartBusinessHeaderLength = 5;

// UART 业务数据最大长度：1024 字节
constexpr std::size_t kMaxUartBusinessLength = 1024;

// UART 完整帧最大长度：1030 字节
constexpr std::size_t kMaxUartFrameLength = kMaxUartBusinessLength + 6;

// 计算 CRC16-Modbus 校验值
//（输入：待校验的字节指针及长度，长度为 0 时指针可为空；输出：16 位 CRC 校验值。）
std::uint16_t uart_crc16_modbus(const std::uint8_t* data, std::size_t size);

// 将业务消息编码为完整的 UART 帧
// 编码成功返回字节数组，失败返回 std::nullopt
//（输入：待编码的业务消息；输出：完整 UART 帧的字节数组，编码失败时返回 std::nullopt。）
std::optional<std::vector<std::uint8_t>> encode_uart_frame(const message::Message& message);
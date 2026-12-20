#pragma once

#include "protocol/UartFrameCodec.h"

/*
该文件作用：声明 UART 接收解码器接口及每次解析返回的消息和错误计数。
UartFrameCodec 负责业务数据转换
UartFrameDecoder 负责从连续字节流中提取完整帧
*/

// UART 接收解码器的对外接口
struct UartDecodeResult
{
    std::vector<message::Message> messages; // 本次成功解析的业务消息
    std::size_t invalid_lengths{};          // 非法长度的数量
    std::size_t crc_errors{};               // CRC 校验失败的数量
    std::size_t invalid_messages{};         // 业务消息非法的数量
    std::size_t timeouts{};                 // 接收超时的数量
};

// UART 字节流的增量解码器。
class UartFrameDecoder
{
public:
    // nullopt indicates a null pointer with a nonzero size.
    // 接收新数据并尝试解析
    //（输入：本批数据的指针及长度；输出：本次解析结果，非零长度配空指针时返回 std::nullopt。）
    std::optional<UartDecodeResult> feed(const std::uint8_t *data, std::size_t size);
    // The caller owns the timer. Expire the pending candidate and rescan its suffix.
    // 接收超时后放弃当前候选帧并重新扫描
    //（输入：无，由调用方在接收超时时调用；输出：本次超时处理的消息及错误计数。）
    UartDecodeResult on_receive_timeout();
    // 清空接收缓冲区
    //（输入：无；输出：无，清空内部缓冲区。）
    void reset();
    // 判断是否还有未处理完的数据
    //（输入：无；输出：布尔值，指示缓冲区是否非空。）
    bool has_pending_data() const;

private:
    // 从缓冲区解析完整帧并更新结果
    //（输入：用于累积本次解析结果的对象引用；输出：无，消息和错误计数写入该对象。）
    void parse(UartDecodeResult &result);
    std::vector<std::uint8_t> buffer_; // 跨调用保存尚未解析完的候选帧或帧头前缀。
};

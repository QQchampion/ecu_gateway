/*
该文件作用：
负责 UART 接收数据的增量解析，从连续字节流中识别完整数据帧，
完成帧头搜索、长度检查、CRC 校验和业务消息还原。

支持半帧、粘连帧及异常帧恢复。
*/

#include "protocol/UartFrameDecoder.h"
#include "UartFrameFields.h"

#include <algorithm>
#include <utility>

using uart_detail::kHeader;
using uart_detail::read_be16;

// 接收一批新字节并逐个触发解析，支持半帧和粘连帧
//（输入：字节指针、数据长度；输出：本次解析结果及错误计数，无效输入返回空值）
std::optional<UartDecodeResult> UartFrameDecoder::feed(const std::uint8_t* data, std::size_t size)
{
    if (!data && size != 0) return std::nullopt;

    UartDecodeResult result;
    for (std::size_t i = 0; i < size; ++i) {
        buffer_.push_back(data[i]);
        parse(result);
    }
    return result;
}

// 从接收缓冲区中搜索并解析完整数据帧，完成长度检查、CRC校验和业务消息还原
//（输入：本次解析结果对象；输出：无，解析结果写入传入对象）
void UartFrameDecoder::parse(UartDecodeResult& result)
{
    while (!buffer_.empty()) {
        // 1. 搜索帧头 AA 55
        const auto header = std::search(buffer_.begin(), buffer_.end(), kHeader, kHeader + 2);
        if (header == buffer_.end()) { // 若没找到
            const bool keep_prefix = buffer_.back() == kHeader[0]; // 判断最后一个字节是否为 AA
            buffer_.erase(buffer_.begin(), buffer_.end() - (keep_prefix ? 1 : 0)); // 删除无效数据，保留可能的帧头前缀
            return;
        }
        buffer_.erase(buffer_.begin(), header);
        
        // 2. 检查 LEN 是否完整、合法
        if (buffer_.size() < 4) return;
        const auto length = read_be16(buffer_.data() + 2);
        if (length < kUartBusinessHeaderLength || length > kMaxUartBusinessLength) {
            // 如果非法，错误计数加1，删除候选帧的第一个字节，重新搜索。
            ++result.invalid_lengths;
            buffer_.erase(buffer_.begin());
            continue;
        }

        // 3. 判断完整帧是否收齐
        const std::size_t crc_offset = 4 + length;
        const std::size_t frame_length = crc_offset + 2; // 整个帧长度
        // 候选帧收齐前保留缓冲区，载荷中的 AA 55 也按普通数据处理。
        if (buffer_.size() < frame_length) return; // 直接 return，保留缓冲区，等待下一次 feed()

        // 4. CRC16 校验
        const auto expected = read_be16(buffer_.data() + crc_offset);
        if (uart_crc16_modbus(buffer_.data() + 2, length + 2) != expected) {
            // 只跳过候选帧的首字节，保留后续字节以重新搜索帧头。
            ++result.crc_errors;
            buffer_.erase(buffer_.begin());
            continue;
        }

        // 5. decode_business_message()
        auto message = uart_detail::decode_business_message(buffer_.data() + 4, length);
        if (message) {
            result.messages.push_back(std::move(*message));
        } else {
            ++result.invalid_messages;
        }
        // 6. 保存消息结果，删除已处理帧
        buffer_.erase(buffer_.begin(), buffer_.begin() + frame_length);
    }
}

// 接收超时后丢弃当前候选帧的起始字节，并尝试重新解析剩余数据
//（输入：无；输出：超时处理结果及错误计数）
UartDecodeResult UartFrameDecoder::on_receive_timeout()
{
    UartDecodeResult result;
    if (has_pending_data()) {
        ++result.timeouts;
        buffer_.erase(buffer_.begin());
        parse(result); // 重新搜索帧头，尝试恢复后续有效数据
    }
    return result;
}

// 清空接收缓冲区，丢弃尚未处理的数据（输入：无；输出：无）
void UartFrameDecoder::reset()
{
    buffer_.clear();
}

// 判断接收缓冲区中是否仍有待处理数据（输入：无；输出：布尔值，表示缓冲区是否非空）
bool UartFrameDecoder::has_pending_data() const
{
    return !buffer_.empty();
}

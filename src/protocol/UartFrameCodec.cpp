/*
该文件作用：

在统一业务消息与 UART 二进制帧之间转换，并计算 CRC。校验消息头和各类载荷字段。
*/

#include "protocol/UartFrameCodec.h"
#include "UartFrameFields.h"

#include <array>
#include <cmath>
#include <string_view>
#include <utility>

namespace
{
    using namespace message;
    using uart_detail::read_be16;
    using Bytes = std::vector<std::uint8_t>;

    // 数组顺序定义 UART 线上编号，与业务枚举的底层值无关。
    constexpr std::array engines{EngineStatus::STOPPED, EngineStatus::STARTING,
                                 EngineStatus::RUNNING, EngineStatus::FAULT};
    constexpr std::array lights{LightType::LOW_BEAM, LightType::HIGH_BEAM, LightType::POSITION};
    constexpr std::array states{LightState::OFF, LightState::ON};
    constexpr std::array results{ControlResult::SUCCESS, ControlResult::FAILED};
    constexpr std::size_t kMaxResponseText = 128;

    // 在映射表中查找枚举值并换算为 UART 线上编号。
    //（输入：枚举值、线上编号映射表和起始编号；输出：对应的 UART 编号，找不到时返回 std::nullopt。）
    template <typename Enum, std::size_t N>
    std::optional<std::uint8_t> wire_value(Enum value, const std::array<Enum, N> &values,
                                           std::uint8_t first = 0)
    {
        for (std::size_t i = 0; i < N; ++i)
        {
            if (values[i] == value)
                // first 编号偏移量（用于适配不同的 UART 协议编号规则，提高函数的通用性）
                return static_cast<std::uint8_t>(first + i);
        }
        return std::nullopt;
    }

    // 按高字节、低字节的顺序追加一个 16 位字段。
    //（输入：目标字节数组和待写入的 16 位值；输出：无，按大端序追加两个字节。）
    void append_be16(Bytes &bytes, std::uint16_t value)
    {
        bytes.push_back(static_cast<std::uint8_t>(value >> 8));
        bytes.push_back(static_cast<std::uint8_t>(value));
    }

    // 校验发送方、接收方和非零业务序列号。
    //（输入：发送方 ID、接收方 ID 和业务序列号；输出：布尔值，指示三个值是否满足 UART 协议限制。）
    bool valid_header(std::uint8_t src, std::uint8_t dst, std::uint32_t seq)
    {
        return src >= 1 && src <= 5 && dst >= 1 && dst <= 5 &&
               seq != 0;
    }

    // 检查 控制结果 与 错误码 是否为协议允许的组合。
    //（输入：控制结果和错误码；输出：布尔值，指示组合是否符合协议。）
    bool valid_result(ControlResult result, ErrorCode code)
    {
        if (result == ControlResult::SUCCESS)
            return code == ErrorCode::SUCCESS;
        if (result != ControlResult::FAILED)
            return false;

        switch (code)
        {
        case ErrorCode::INVALID_PARAMETER:
        case ErrorCode::UNSUPPORTED_COMMAND:
        case ErrorCode::UNSUPPORTED_LIGHT:
        case ErrorCode::EXECUTION_FAILED:
            return true;
        default:
            return false;
        }
    }

    // 检查文本是否为UTF-8 编码规范。
    //（输入：待校验的文本字节视图；输出：布尔值，指示文本是否符合 UTF-8 编码。）
    bool valid_utf8(std::string_view text)
    {
        for (std::size_t i = 0; i < text.size();)
        {
            const auto lead = static_cast<std::uint8_t>(text[i++]);
            if (lead < 0x80)
                continue;
            if (lead < 0xC2 || lead > 0xF4)
                return false;

            const std::size_t continuation = lead < 0xE0 ? 1 : lead < 0xF0 ? 2
                                                                           : 3;
            if (text.size() - i < continuation)
                return false;
            const auto second = static_cast<std::uint8_t>(text[i]);
            // Exclude overlong encodings, surrogate code points and values above U+10FFFF.
            if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second >= 0xA0) ||
                (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F))
                return false;
            for (std::size_t n = 0; n < continuation; ++n)
            {
                if ((static_cast<std::uint8_t>(text[i++]) & 0xC0) != 0x80)
                    return false;
            }
        }
        return true;
    }

    // 检测 状态报文 
    // 检查 车速、转速 和 冷却液温度 是否落在业务允许范围内。
    //（输入：车速、转速和冷却液温度；输出：布尔值，指示三项数值是否均在允许范围内。）
    bool valid_status(double speed, std::uint32_t rpm, double temperature)
    {
        return speed >= 0 && speed <= 300 && rpm <= 10000 &&
               temperature >= -40 && temperature <= 150;
    }

    // 按消息类型校验载荷并追加二进制字段，校验失败时返回 false。
    //（输入：业务消息和用于写入载荷的帧字节数组；输出：布尔值，成功时将载荷追加到帧中，校验失败返回 false。）
    bool append_payload(const Message &message, Bytes &frame)
    {
        switch (message.msg_type)
        {
        case MessageType::STATUS:
        {
            // get_if 不仅检查数据类型，还能获取对应的数据。
            const auto *status = std::get_if<StatusPayload>(&message.payload);
            if (!status || !valid_status(status->speed_kmh, status->rpm, status->coolant_temp_c))
                return false;
            const auto engine = wire_value(status->engine_status, engines);
            if (!engine)
                return false;
            append_be16(frame, static_cast<std::uint16_t>(std::lround(status->speed_kmh * 10)));
            append_be16(frame, static_cast<std::uint16_t>(status->rpm));
            append_be16(frame, static_cast<std::uint16_t>(std::lround(status->coolant_temp_c * 10)));
            frame.push_back(*engine);
            return true;
        }
        case MessageType::CONTROL_REQ:
        {
            const auto *request = std::get_if<ControlReqPayload>(&message.payload);
            if (!request || request->command != ControlCommand::SET_LIGHT)
                return false;
            const auto light = wire_value(request->light, lights, 1);
            const auto state = wire_value(request->state, states);
            if (!light || !state)
                return false;
            frame.insert(frame.end(), {0x01, *light, *state});
            return true;
        }
        case MessageType::CONTROL_RESP:
        {
            const auto *response = std::get_if<ControlRespPayload>(&message.payload);
            if (!response || !valid_result(response->result, response->error_code) ||
                response->message.size() > kMaxResponseText || !valid_utf8(response->message))
                return false;

            frame.push_back(*wire_value(response->result, results));
            append_be16(frame, static_cast<std::uint16_t>(response->error_code));
            frame.push_back(static_cast<std::uint8_t>(response->message.size()));
            frame.insert(frame.end(), response->message.begin(), response->message.end());
            return true;
        }
        case MessageType::HEARTBEAT:
            // holds_alternative 用于检查存储的数据类型
            return std::holds_alternative<HeartbeatPayload>(message.payload);
        }
        return false;
    }

    // 校验指定类型的载荷长度和字段值，再还原为统一消息模型的载荷。
    //（输入：消息类型、载荷字节指针及长度；输出：还原后的载荷，长度或字段不合法时返回 std::nullopt。）
    std::optional<Payload> decode_payload(MessageType type, const std::uint8_t *bytes, std::size_t size)
    {
        switch (type)
        {
        case MessageType::STATUS:
        {
            // 检查 Payload长度 以及 发动机状态编号是否超出枚举映射表范围（0～3）
            if (size != 7 || bytes[6] >= engines.size())
                return std::nullopt;
            // 按 16 位补码还原有符号温度，再换算为摄氏度。
            const auto raw_temperature = read_be16(bytes + 4);
            const int temperature = raw_temperature < 0x8000
                                        ? raw_temperature // 温度值为正数
                                        : static_cast<int>(raw_temperature) - 0x10000; // 温度为负数

            const StatusPayload status{read_be16(bytes) / 10.0, read_be16(bytes + 2),
                                       temperature / 10.0, engines[bytes[6]]};
            if (valid_status(status.speed_kmh, status.rpm, status.coolant_temp_c))
                return status;
            return std::nullopt;
        }
        case MessageType::CONTROL_REQ:
            if (size != 3 || bytes[0] != 0x01 || bytes[1] == 0 ||
                bytes[1] > lights.size() || bytes[2] >= states.size())
                return std::nullopt;
            return ControlReqPayload{ControlCommand::SET_LIGHT, lights[bytes[1] - 1], states[bytes[2]]};
        case MessageType::CONTROL_RESP:
        {
            if (size < 4 || bytes[0] >= results.size())
                return std::nullopt;
            const auto result = results[bytes[0]];
            const auto code = static_cast<ErrorCode>(read_be16(bytes + 1));
            const std::size_t text_size = bytes[3];
            if (text_size > kMaxResponseText || text_size != size - 4 || !valid_result(result, code))
                return std::nullopt;
            // string_view将二进制转为字符串
            const std::string_view text(reinterpret_cast<const char *>(bytes + 4), text_size);
            if (!valid_utf8(text))
                return std::nullopt;
            return ControlRespPayload{result, code, std::string(text)};
        }
        case MessageType::HEARTBEAT:
            if (size == 0)
                return HeartbeatPayload{};
            return std::nullopt;
        }
        return std::nullopt;
    }
} // namespace

// 以 0xFFFF 为初值，使用反射多项式 0xA001 逐字节计算 CRC。
// 计算CRC16，返回值为CRC效验码
//（输入：待校验的字节指针及长度，长度为 0 时指针可为空；输出：计算得到的 16 位 CRC 值。）
std::uint16_t uart_crc16_modbus(const std::uint8_t *data, std::size_t size)
{
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i)
    {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
        {
            const auto low_bit = crc & 1;
            crc >>= 1;
            if (low_bit)
                crc ^= 0xA001;
        }
    }
    return crc;
}

// 校验业务消息，写入公共头和载荷，再回填长度并追加 CRC。
//（输入：待编码的业务消息；输出：完整 UART 帧，业务数据不符合协议时返回 std::nullopt。）
std::optional<std::vector<std::uint8_t>> encode_uart_frame(const message::Message &message)
{
    // 检查 目标、发送方 和 序列号 是否合规
    const auto src = static_cast<std::uint8_t>(message.src_id);
    const auto dst = static_cast<std::uint8_t>(message.dst_id);
    if (!valid_header(src, dst, message.seq))
        return std::nullopt;

    // 创建UART帧的字节数组,插入帧头、目标、发送方 和 类型
    Bytes frame{uart_detail::kHeader[0], uart_detail::kHeader[1], 0, 0, src, dst,
                static_cast<std::uint8_t>(message.msg_type)};
    // 插入四字节大端业务序列号
    frame.push_back(static_cast<std::uint8_t>(message.seq >> 24));
    frame.push_back(static_cast<std::uint8_t>(message.seq >> 16));
    frame.push_back(static_cast<std::uint8_t>(message.seq >> 8));
    frame.push_back(static_cast<std::uint8_t>(message.seq));
    // 插入消息具体业务Payload
    if (!append_payload(message, frame))
        return std::nullopt;

    // 获取业务消息总长度
    const std::size_t length = frame.size() - 4;
    if (length > kMaxUartBusinessLength)
        return std::nullopt;
    frame[2] = static_cast<std::uint8_t>(length >> 8);
    frame[3] = static_cast<std::uint8_t>(length);
    // CRC 从 LEN 高字节算起，覆盖整个业务消息，并以高字节先发。
    append_be16(frame, uart_crc16_modbus(frame.data() + 2, length + 2));
    return frame;
}

// 从已通过 CRC 校验的业务段读取公共头和载荷，字段非法时返回空值。
//（输入：已通过 CRC 校验的业务消息字节及长度；输出：还原后的业务消息，字段非法时返回 std::nullopt。）
std::optional<message::Message> uart_detail::decode_business_message(const std::uint8_t *data,
                                                                     std::size_t size)
{
    if (size < kUartBusinessHeaderLength || size > kMaxUartBusinessLength)
        return std::nullopt;
    const auto seq = uart_detail::read_be32(data + 3);
    if (!valid_header(data[0], data[1], seq))
        return std::nullopt;

    const auto type = static_cast<MessageType>(data[2]);
    auto payload = decode_payload(type, data + kUartBusinessHeaderLength,
                                  size - kUartBusinessHeaderLength);
    if (!payload)
        return std::nullopt;
    return Message{static_cast<DeviceId>(data[0]), static_cast<DeviceId>(data[1]),
                   type, seq, std::move(*payload)};
}

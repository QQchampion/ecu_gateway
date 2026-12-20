/*
该文件作用：

验证 UART 编解码、固定 CRC 与参考帧、消息字段边界及增量接收中的异常恢复。
*/

#include "protocol/UartFrameCodec.h"
#include "protocol/UartFrameDecoder.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace message;
using Bytes = std::vector<std::uint8_t>;

const std::array<Bytes, 5> golden{{
    {0xAA, 0x55, 0x00, 0x07, 0x02, 0x04, 0x04, 0x00, 0x00, 0x00, 0x01, 0x52, 0x59},
    {0xAA, 0x55, 0x00, 0x0A, 0x05, 0x02, 0x02, 0x00, 0x00, 0x00, 0x2A, 0x01, 0x01, 0x01, 0xFB, 0x54},
    {0xAA, 0x55, 0x00, 0x0B, 0x02, 0x05, 0x03, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x00, 0xAE, 0xF0},
    {0xAA, 0x55, 0x00, 0x0E, 0x01, 0x03, 0x01, 0x00, 0x00, 0x12, 0x34, 0x02, 0x58, 0x07, 0xD0, 0xFF, 0x85, 0x02, 0xCB, 0x6E},
    {0xAA, 0x55, 0x00, 0x11, 0x02, 0x05, 0x03, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x06, 0xE6, 0x88, 0x90, 0xE5, 0x8A, 0x9F, 0xD1, 0x51},
}};

// 判断测试结果是否符合预期
//（输入：检查结果和失败描述；输出：无，失败时输出描述并退出进程。）
void check(bool pass, const char* description)
{
    if (!pass) {
        std::cerr << "FAIL: " << description << '\n';
        std::exit(1);
    }
}

// 修改测试帧后重算 CRC，使该帧能继续进入业务字段校验。
//（输入：包含 CRC 字段的测试帧引用；输出：无，就地更新帧尾的 CRC。）
void update_crc(Bytes& frame)
{
    const auto crc = uart_crc16_modbus(frame.data() + 2, frame.size() - 4);
    frame[frame.size() - 2] = static_cast<std::uint8_t>(crc >> 8);
    frame.back() = static_cast<std::uint8_t>(crc);
}

// 将测试字节数组送入解码器，并取出有效输入对应的解析结果。
//（输入：解码器引用和待输入的测试字节；输出：本次解析结果。）
UartDecodeResult feed(UartFrameDecoder& decoder, const Bytes& bytes)
{
    return decoder.feed(bytes.data(), bytes.size()).value();
}

// 将字节数组拼到测试输入末尾，用于构造连续输入。
//（输入：目标字节数组和待追加的字节数组；输出：无，字节追加到目标数组末尾。）
void append(Bytes& bytes, const Bytes& suffix)
{
    bytes.insert(bytes.end(), suffix.begin(), suffix.end());
}

// 验证编码对序列号、载荷字段和业务边界的处理。
//（输入：心跳、控制响应和状态样例消息；输出：无，任一检查失败时终止测试。）
void test_boundaries(const Message& heartbeat, const Message& response, const Message& status)
{
    auto candidate = response;
    auto& payload = std::get<ControlRespPayload>(candidate.payload);

    // 最大边界测试
    payload.message = std::string(128, 'x');
    candidate.seq = std::numeric_limits<std::uint32_t>::max();
    const auto max_response = encode_uart_frame(candidate);
    // 检查编码是否成功、完整帧长度是否正确、文本长度字段是否为128
    check(max_response && max_response->size() == 145 && (*max_response)[14] == 128,
          "maximum control text and sequence");

    // 最大序列号测试
    UartFrameDecoder decoder;
    const auto decoded = feed(decoder, *max_response);
    check(decoded.messages.size() == 1 && decoded.messages[0].seq == candidate.seq &&
          std::get<ControlRespPayload>(decoded.messages[0].payload).message == payload.message,
          "maximum control response round trip");


    // 非法数据测试
    payload.message.push_back('x');
    check(!encode_uart_frame(candidate), "129-byte response text rejected");
    // 非法 UTF-8
    payload.message = "\xC0\x80";
    check(!encode_uart_frame(candidate), "invalid UTF-8 rejected");
    payload.message.clear();
    payload.error_code = ErrorCode::EXECUTION_FAILED;
    check(!encode_uart_frame(candidate), "inconsistent result and error rejected");

    candidate = heartbeat;
    candidate.seq = 0;
    check(!encode_uart_frame(candidate), "zero sequence rejected");

    // 保存一个序列号及其预期的大端字节序列。
    struct SequenceCase {
        std::uint32_t value; // 业务序列号
        std::array<std::uint8_t, 4> wire; // 线上四个字节
    };
    const SequenceCase sequences[] = {
        {1, {0, 0, 0, 1}},
        {65535, {0, 0, 0xFF, 0xFF}},
        {65536, {0, 1, 0, 0}},
        {0x12345678, {0x12, 0x34, 0x56, 0x78}},
        {std::numeric_limits<std::uint32_t>::max(), {0xFF, 0xFF, 0xFF, 0xFF}},
    };
    for (const auto& sequence : sequences) {
        candidate.seq = sequence.value;
        const auto frame = encode_uart_frame(candidate);
        check(frame && std::equal(sequence.wire.begin(), sequence.wire.end(), frame->begin() + 7),
              "sequence encoded in big-endian order");

        auto input = golden[0];
        std::copy(sequence.wire.begin(), sequence.wire.end(), input.begin() + 7);
        update_crc(input);
        const auto result = feed(decoder, input);
        check(result.messages.size() == 1 && result.messages[0].seq == sequence.value,
              "big-endian sequence decoded");
    }
    candidate = heartbeat;
    candidate.dst_id = static_cast<DeviceId>(6);
    check(!encode_uart_frame(candidate), "unknown device rejected");
    candidate = heartbeat;
    candidate.msg_type = static_cast<MessageType>(0xFF);
    check(!encode_uart_frame(candidate), "unknown type rejected");
    candidate.msg_type = MessageType::STATUS;
    check(!encode_uart_frame(candidate), "mismatched variant rejected");

    candidate = status;
    auto& values = std::get<StatusPayload>(candidate.payload);
    values.engine_status = static_cast<EngineStatus>(9);
    check(!encode_uart_frame(candidate), "invalid engine enum rejected");
    values.engine_status = EngineStatus::RUNNING;

    // 非法数据测试
    values.rpm = 10001;
    check(!encode_uart_frame(candidate), "rpm outside business range");
    values.rpm = 10000;
    values.coolant_temp_c = -40.01;
    check(!encode_uart_frame(candidate), "temperature outside business range");
    values.coolant_temp_c = -40;
    values.speed_kmh = std::numeric_limits<double>::quiet_NaN();
    check(!encode_uart_frame(candidate), "non-finite speed rejected");
    values.speed_kmh = 300;
    check(encode_uart_frame(candidate).has_value(), "STATUS boundary values accepted");
    values.speed_kmh = 60.06;
    values.coolant_temp_c = -12.36;
    const auto rounded = feed(decoder, encode_uart_frame(candidate).value());
    const auto& rounded_status = std::get<StatusPayload>(rounded.messages.at(0).payload);
    check(rounded_status.speed_kmh == 60.1 && rounded_status.coolant_temp_c == -12.4,
          "STATUS rounds to the nearest tenth");
}

// 测试分段输入、粘连帧和异常恢复
//（输入：无，使用预定义的参考帧；输出：无，任一检查失败时终止测试。）
void test_stream()
{
    UartFrameDecoder decoder;
    const auto& heartbeat = golden[0];

    for (std::size_t split = 1; split < heartbeat.size(); ++split) {
        const auto first = decoder.feed(heartbeat.data(), split).value();
        check(first.messages.empty() && decoder.has_pending_data(), "half frame retained");
        const auto second = decoder.feed(heartbeat.data() + split, heartbeat.size() - split).value();
        check(second.messages.size() == 1 && !decoder.has_pending_data(), "half frame completed");
    }

    // 验证长串无帧头的噪声后仍能识别有效帧。
    Bytes stream(65536, 0xFF);
    stream.push_back(0xAA);
    for (const auto& frame : golden) append(stream, frame);
    check(feed(decoder, stream).messages.size() == golden.size(), "garbage, overlapping sync and glued frames");

    for (const Bytes& prefix : {Bytes{0xAA, 0x55, 0, 6}, Bytes{0xAA, 0x55, 4, 1}}) {
        stream = prefix;
        append(stream, heartbeat);
        const auto result = feed(decoder, stream);
        check(result.invalid_lengths == 1 && result.messages.size() == 1, "invalid length and recovery");
    }
    stream = heartbeat;
    std::swap(stream[stream.size() - 2], stream.back());
    append(stream, heartbeat);
    const auto crc_failure = feed(decoder, stream);
    check(crc_failure.crc_errors == 1 && crc_failure.messages.size() == 1, "CRC byte order and recovery");

    // 外层候选校验失败时，缓冲区中可能已有一帧完整的有效消息。
    stream = {0xAA, 0x55, 0, 13};
    append(stream, heartbeat);
    stream.insert(stream.end(), {0, 0});
    const auto nested = feed(decoder, stream);
    check(nested.crc_errors == 1 && nested.messages.size() == 1, "rescan after CRC failure");

    // 让业务字段非法的帧通过 CRC 校验，验证解码器能拒绝该帧并接收随后的心跳帧。
    //（输入：业务字段非法的测试帧，使用捕获的解码器和心跳帧；输出：无，验证坏帧被拒绝且后续心跳能被解析。）
    const auto reject_then_recover = [&](Bytes frame) {
        update_crc(frame);
        append(frame, heartbeat);
        const auto result = feed(decoder, frame);
        check(result.invalid_messages == 1 && result.messages.size() == 1, "invalid business frame and recovery");
    };
    stream = heartbeat;
    stream[6] = 0xFF;
    reject_then_recover(stream);
    stream = heartbeat;
    stream[10] = 0;
    reject_then_recover(stream);
    stream = golden[1];
    stream[13] = 0x02;
    reject_then_recover(stream);
    stream = golden[3];
    stream[11] = 0xFF;
    reject_then_recover(stream);
    stream = golden[3];
    stream[17] = 4;
    reject_then_recover(stream);
    stream = golden[2];
    stream[14] = 1;
    reject_then_recover(stream);
    stream = golden[4];
    stream[15] = 0xFF;
    reject_then_recover(stream);
    stream = golden[1];
    stream[6] = 4;
    reject_then_recover(stream);

    stream = {0xAA, 0x55, 0x04, 0x00};
    stream.resize(kMaxUartFrameLength, 0);
    stream[6] = 4;
    stream[10] = 1;
    check(feed(decoder, stream).crc_errors == 1 && !decoder.has_pending_data(),
          "1030-byte candidate reaches CRC without growing the pending buffer");
    reject_then_recover(stream); // CRC-valid but a HEARTBEAT cannot contain 1017 payload bytes.

    stream = {0xAA, 0x55, 0x04, 0x00};
    append(stream, heartbeat);
    check(feed(decoder, stream).messages.empty(), "unfinished candidate retained");
    const auto timeout = decoder.on_receive_timeout();
    check(timeout.timeouts == 1 && timeout.messages.size() == 1 && !decoder.has_pending_data(),
          "timeout rescans buffered suffix");
    check(decoder.on_receive_timeout().timeouts == 0, "idle timeout has no effect");
    check(!decoder.feed(nullptr, 1) && decoder.feed(nullptr, 0).has_value(), "null input handling");
    decoder.feed(heartbeat.data(), 1);
    decoder.reset();
    check(!decoder.has_pending_data(), "reset clears partial sync");
}
}  // namespace

// 校验标准 CRC 向量、参考帧和消息往返，再运行边界与流式测试。
//（输入：无；输出：全部检查通过时返回 0，失败时由检查函数以非零状态退出。）
int main()
{
    const std::string check_vector = "123456789";
    check(uart_crc16_modbus(reinterpret_cast<const std::uint8_t*>(check_vector.data()),
                           check_vector.size()) == 0x4B37, "CRC-16/MODBUS standard vector");

    const std::array<Message, 5> inputs{{
        {DeviceId::BCM_ECU, DeviceId::GATEWAY, MessageType::HEARTBEAT, 1, HeartbeatPayload{}},
        {DeviceId::EXTERNAL_CLIENT, DeviceId::BCM_ECU, MessageType::CONTROL_REQ, 42,
         ControlReqPayload{ControlCommand::SET_LIGHT, LightType::LOW_BEAM, LightState::ON}},
        {DeviceId::BCM_ECU, DeviceId::EXTERNAL_CLIENT, MessageType::CONTROL_RESP, 42,
         ControlRespPayload{ControlResult::SUCCESS, ErrorCode::SUCCESS, ""}},
        {DeviceId::POWER_ECU, DeviceId::CLUSTER_ECU, MessageType::STATUS, 0x1234,
         StatusPayload{60.0, 2000, -12.3, EngineStatus::RUNNING}},
        {DeviceId::BCM_ECU, DeviceId::EXTERNAL_CLIENT, MessageType::CONTROL_RESP, 42,
         ControlRespPayload{ControlResult::SUCCESS, ErrorCode::SUCCESS, u8"成功"}},
    }};

    UartFrameDecoder decoder;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto frame = encode_uart_frame(inputs[i]);
        check(frame && *frame == golden[i], "encoder matches complete reference frame");
        const auto result = feed(decoder, golden[i]);
        check(result.messages.size() == 1, "complete reference frame decoded");
        const auto& output = result.messages[0];
        check(output.src_id == inputs[i].src_id && output.dst_id == inputs[i].dst_id &&
              output.msg_type == inputs[i].msg_type && output.seq == inputs[i].seq &&
              encode_uart_frame(output) == frame, "all fields round trip");

        if (output.msg_type == MessageType::STATUS) {
            const auto& status = std::get<StatusPayload>(output.payload);
            check(status.speed_kmh == 60.0 && status.rpm == 2000 && status.coolant_temp_c == -12.3 &&
                  status.engine_status == EngineStatus::RUNNING, "signed and scaled STATUS fields");
        }
        if (i == 4) check(std::get<ControlRespPayload>(output.payload).message == u8"成功", "UTF-8 decoded");
    }

    test_boundaries(inputs[0], inputs[4], inputs[3]);
    test_stream();
    std::cout << "PASS: CRC 0x4B37, five reference frames, four message round trips, boundaries and stream recovery\n";
}

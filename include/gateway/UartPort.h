/*
该文件作用：

声明 Linux 串口端口的生命周期、消息收发和超时接口，以及端口独立维护的收发状态。
*/

#pragma once

#include "protocol/UartFrameDecoder.h"

#include <chrono>
#include <deque>
#include <string>
#include <system_error>
#include <termios.h>

// 管理单个 Linux 串口及其独立收发状态，借用 Gateway 的 epoll。
class UartPort {
public:
    using Clock = std::chrono::steady_clock;
    // 描述入队结果，供调用方区分消息错误、容量不足和链路故障。
    enum class QueueResult { queued, closed, invalid_message, full, event_error };

    // 保存一次串口事件的处理结果
    // 结果结构体
    struct EventResult {
        UartDecodeResult decoded; // 本轮交付的消息和解析计数
        bool disconnected{}; // 本轮是否关闭了串口链路
        std::error_code error; // 本轮 I/O 或事件更新错误
    };

    static constexpr std::size_t max_queued_bytes = 16 * 1024; // 发送队列容量上限

    // 创建尚未打开的串口端口。
    //（输入：无；输出：无，初始化为关闭状态）
    UartPort() = default;
    // 销毁端口并释放串口资源。
    //（输入：无；输出：无，关闭仍持有的串口）
    ~UartPort();// 销毁对象并释放资源
    UartPort(const UartPort&) = delete;
    UartPort& operator=(const UartPort&) = delete;

    // 打开并配置串口
    //（输入：设备路径和在端口使用期间有效的 epoll fd；输出：错误码，成功时为空）
    std::error_code open(const std::string& path, int epoll_fd);

    // 	获取串口描述符
    //（输入：无；输出：串口 fd，关闭时为 -1）
    int fd() const noexcept { return fd_; }

    // 将消息加入发送队列
    //（输入：待发送消息；输出：入队结果）
    QueueResult enqueue(const message::Message& message);

    // 丢弃尚未开始发送的帧（输入：无；输出：无返回值，保留已经发送一部分的帧）
    void discard_unsent();

    // 处理串口读写事件
    //（输入：事件掩码和当前时间；输出：解码结果、断开状态及错误码）
    EventResult handle_events(std::uint32_t events, Clock::time_point now);

    // 	检查接收超时
    //（输入：当前时间；输出：超时处理恢复的消息和计数）
    UartDecodeResult check_receive_timeout(Clock::time_point now);

    // 关闭串口并清理状态
    //（输入：无；输出：无，取消监听并清理收发状态）
    void close() noexcept;

private:
    std::error_code read_ready(UartDecodeResult& decoded, Clock::time_point now);
    std::error_code flush_writes();
    std::error_code set_write_interest(bool enabled);
    void update_receive_deadlines(Clock::time_point now);

    int fd_{-1}; // 串口自己的文件描述符，关闭时为 -1
    int epoll_fd_{-1}; // Gateway 提供的 epoll 描述符
    termios original_termios_{}; // 保存串口原来的配置
    UartFrameDecoder decoder_; // 负责接收数据的增量解码
    std::deque<std::vector<std::uint8_t>> send_queue_; // 保存等待发送的 UART 帧
    std::size_t send_offset_{}; // 记录当前帧已经发送了多少字节
    std::size_t queued_bytes_{}; // 记录发送队列占用了多少字节
    std::optional<Clock::time_point> idle_deadline_; // 接收空闲超时时间
    std::optional<Clock::time_point> candidate_deadline_; // 候选帧最长等待时间
};

/*
该文件作用：

管理 Linux 串口配置及 epoll 注册。发送和接收数据，以及处理超时和异常。
*/

#include "gateway/UartPort.h"

#include <cerrno>
#include <fcntl.h>
#include <iterator>
#include <sys/epoll.h>
#include <unistd.h>
#include <utility>

namespace
{
    constexpr auto receive_idle_timeout = std::chrono::milliseconds(200);
    constexpr auto candidate_max_age = std::chrono::milliseconds(500);
    constexpr std::size_t read_budget = 16 * 1024;

    // 将最近一次失败的系统调用错误转为可返回的错误码。
    // （输入：无，读取 errno；输出：当前系统错误码）
    std::error_code system_error()
    {
        return {errno, std::generic_category()};
    }

    // 配置串口参数： 115200 8N1、Raw 和无流控，并读回检查关键设置。
    // （输入：串口 fd 和原始配置副本；输出：配置错误码，成功时为空）
    std::error_code configure_terminal(int fd, termios settings)
    {
        // 1. 设置 Raw 模式 ：将串口设置为原始数据模式
        cfmakeraw(&settings);
        // 2. 设置具体串口参数
        settings.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
        settings.c_cflag |= CS8 | CREAD | CLOCAL;
        settings.c_iflag &= ~(IXON | IXOFF | IXANY);
        settings.c_cc[VMIN] = 1;
        settings.c_cc[VTIME] = 0;
        // 3. 设置波特率并应用配置
        if (cfsetispeed(&settings, B115200) < 0 || // 输入波特率
            cfsetospeed(&settings, B115200) < 0 || // 输出波特率
            tcsetattr(fd, TCSANOW, &settings) < 0) // 将配置真正应用到串口设备
            return system_error();
        // 4. 读回检查
        termios actual{};
        if (tcgetattr(fd, &actual) < 0) // 重新读取实际配置
            return system_error();
        // 5. 比较波特率、数据位、校验位等关键设置
        constexpr tcflag_t serial_flags = CSIZE | PARENB | CSTOPB | CRTSCTS | CLOCAL | CREAD;
        if (cfgetispeed(&actual) != B115200 || cfgetospeed(&actual) != B115200 ||
            (actual.c_cflag & serial_flags) != (settings.c_cflag & serial_flags) ||
            (actual.c_iflag & (IXON | IXOFF | IXANY)) ||
            actual.c_cc[VMIN] != 1 || actual.c_cc[VTIME] != 0)
            return std::make_error_code(std::errc::invalid_argument);
        return {};
    }

    // 	合并解码结果
    // （输入：累计结果和本批结果；输出：无，更新累计结果）
    void append_result(UartDecodeResult &to, UartDecodeResult from)
    {
        to.messages.insert(to.messages.end(), std::make_move_iterator(from.messages.begin()),
                           std::make_move_iterator(from.messages.end()));
        to.invalid_lengths += from.invalid_lengths;
        to.crc_errors += from.crc_errors;
        to.invalid_messages += from.invalid_messages;
        to.timeouts += from.timeouts;
    }
} // namespace

// 销毁端口时释放仍持有的串口及其监听。
// （输入：无；输出：无，执行关闭清理）
UartPort::~UartPort()
{
    close();
}

// 打开并配置串口，将其注册到调用方的 epoll，失败时回滚。
// （输入：设备路径和 epoll fd；输出：错误码，成功时为空）
std::error_code UartPort::open(const std::string &path, int epoll_fd)
{
    if (fd_ >= 0)
        return std::make_error_code(std::errc::device_or_resource_busy);
    // 1. ::open()：Linux 提供的系统调用接口
    const int fd = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return system_error();

    // 2. 保存原来的串口配置
    if (tcgetattr(fd, &original_termios_) < 0) // tcgetattr()：读取当前串口配置。
    {
        const auto error = system_error();
        ::close(fd);
        return error;
    }
    // 3. 配置串口
    auto error = configure_terminal(fd, original_termios_);
    // 4. 注册 epoll
    if (!error)
    {

        epoll_event event{};
        event.events = EPOLLIN;
        event.data.fd = fd; // 保存串口 fd，方便后续识别事件来源
        if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &event) < 0)
            error = system_error();
    }
    // 5. 失败时回滚，将配置改为以前
    if (error)
    {
        tcsetattr(fd, TCSANOW, &original_termios_); // tcsetattr()：设置当前串口配置。
        ::close(fd);
        return error;
    }

    fd_ = fd;
    epoll_fd_ = epoll_fd;
    return {};
}

// 消息进入发送队列 并检查容量，首次入队时开启可写监听。
// （输入：待发送的业务消息；输出：入队结果，包括编码失败、容量不足或事件更新失败）
UartPort::QueueResult UartPort::enqueue(const message::Message &message)
{
    // 1. 检查串口是否打开
    if (fd_ < 0)
        return QueueResult::closed;
    // 2. 将 Message 编码成二进制帧
    auto frame = encode_uart_frame(message);
    if (!frame)
        return QueueResult::invalid_message;
    // 3. 检查发送队列容量
    if (frame->size() > max_queued_bytes - queued_bytes_) // queued_bytes_：目前已经占用的容量
        return QueueResult::full;
    // 4. 将数据放入发送队列
    const bool was_empty = send_queue_.empty();
    send_queue_.push_back(std::move(*frame));
    // 5. 开启 EPOLLOUT
    // 如果原来队列为空，现在加入了第一条消息，就需要开启 EPOLLOUT 监听
    if (was_empty && set_write_interest(true))
    {
        close();
        return QueueResult::event_error;
    }
    // 6. 更新队列
    queued_bytes_ += send_queue_.back().size();
    return QueueResult::queued;
}

// 丢弃未发帧（输入：无；输出：无返回值，帧头已发送时保留剩余字节以维护串口帧边界）
void UartPort::discard_unsent()
{
    while (send_queue_.size() > (send_offset_ == 0 ? 0U : 1U)) {
        queued_bytes_ -= send_queue_.back().size();
        send_queue_.pop_back();
    }
    // 保留可写监听，由原有发送事件处理空队列及监听更新错误。
}

// 更新可写事件监听，同时保留可读监听。
// （输入：是否开启可写监听；输出：错误码，更新成功时为空）
std::error_code UartPort::set_write_interest(bool enabled)
{
    epoll_event event{};
    event.events = EPOLLIN;
    if (enabled)
        event.events |= EPOLLOUT;
    event.data.fd = fd_;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd_, &event) < 0)
        return system_error();
    return {};
}

// 真正执行串口发送
// 从队首偏移续写，整帧完成时出队，排空后关闭可写监听。
// （输入：无，使用端口的发送状态；输出：错误码，写完或暂时不可写时为空）
std::error_code UartPort::flush_writes()
{
    // 超时可能已撤销全部待发帧，空队列也要走末尾的 EPOLLOUT 注销路径。
    while (!send_queue_.empty())
    {
        // 2. 获取队首帧
        const auto &frame = send_queue_.front();
        // 3. 真正发送数据
        const ssize_t count = write(fd_, frame.data() + send_offset_, frame.size() - send_offset_);
        // 4. 更新发送偏移量
        if (count > 0)
        {
            send_offset_ += static_cast<std::size_t>(count);
            // 5. 判断整帧是否发送完成
            if (send_offset_ == frame.size())
            {
                queued_bytes_ -= frame.size();
                send_queue_.pop_front();
                send_offset_ = 0;
            }
            continue;
        }
        // 6. 处理特殊情况
        if (count == 0) // 返回错误
            return std::make_error_code(std::errc::io_error);
        if (errno == EINTR) // 重新尝试
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) // EAGAIN：暂时返回 EWOULDBLOCK：返回系统错误
            return {};
        return system_error();
    }
    // 7. 关闭 EPOLLOUT
    return set_write_interest(false);
}

// 更新接收超时期限
// （输入：当前单调时钟时间；输出：无，更新两个接收期限）
void UartPort::update_receive_deadlines(Clock::time_point now)
{
    if (!decoder_.has_pending_data())
    {
        idle_deadline_.reset();
        candidate_deadline_.reset();
        return;
    }
    idle_deadline_ = now + receive_idle_timeout;
    if (!candidate_deadline_)
        candidate_deadline_ = now + candidate_max_age;
}

// 读取串口数据并交给 Decoder
// （输入：累计解码结果和当前时间；输出：读错误码，并将收到的消息与计数写入累计结果）
std::error_code UartPort::read_ready(UartDecodeResult &decoded, Clock::time_point now)
{
    // 1. 准备接收缓冲区
    std::uint8_t buffer[256];
    std::size_t total = 0;
    // 2. 控制单轮读取量
    /*
        为什么要存在单轮或者上限？
        因为 Gateway 可能同时监听 TCP、UART 和 timerfd。
        如果 UART 一直有大量数据，读取函数就可能长时间占用事件循环。
        设置预算，可以避免 UART 一直占用 CPU，影响其他通信任务。
    */
    while (total < read_budget)
    {
        // 3. 真正读取串口数据
        const ssize_t count = read(fd_, buffer, sizeof(buffer));
        if (count > 0)
        {
            total += static_cast<std::size_t>(count);
        // 4. 将数据交给 Decoder
            auto batch = decoder_.feed(buffer, static_cast<std::size_t>(count)).value();
            // 当前候选处理结束后，剩余的新候选可重新计算最长等待期限。
            if (!batch.messages.empty() || batch.invalid_lengths || batch.crc_errors ||
                batch.invalid_messages)
                candidate_deadline_.reset();
            append_result(decoded, std::move(batch));
            update_receive_deadlines(now);
            continue;
        }
        if (count == 0)
            return std::make_error_code(std::errc::io_error);
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return {};
        return system_error();
    }
    return {};
}

// 	检查并处理接收超时
// （输入：当前单调时钟时间；输出：本次超时计数及恢复的消息，未到期时为空结果）
UartDecodeResult UartPort::check_receive_timeout(Clock::time_point now)
{
    if (!idle_deadline_ || (now < *idle_deadline_ && now < *candidate_deadline_))
        return {};

    auto result = decoder_.on_receive_timeout();
    candidate_deadline_.reset();
    update_receive_deadlines(now);
    return result;
}

// 处理 epoll 事件，遇到挂断或致命错误时关闭端口。
// （输入：epoll 事件掩码和当前时间；输出：解析结果、断开状态及错误码）
UartPort::EventResult UartPort::handle_events(std::uint32_t events, Clock::time_point now)
{
    // 1. 检查串口是否仍然打开
    EventResult result;
    if (fd_ < 0)
        return result;
    // 2. 处理接收事件 EPOLLIN
    if (events & (EPOLLIN | EPOLLHUP)) // 可读事件或挂断事件
    {
        if (candidate_deadline_ && now >= *candidate_deadline_)
            append_result(result.decoded, check_receive_timeout(now));
        // 真正读取数据的工作交给 read_ready()
        result.error = read_ready(result.decoded, now);
    }
    // 3. 处理异常和发送事件
    // 如果之前没有错误，但 epoll 通知发生了异常，就记录一个 I/O 错误
    if (!result.error && (events & EPOLLERR))
        result.error = std::make_error_code(std::errc::io_error);
    //  出现悬挂，则不调用发送
    if (!result.error && !(events & EPOLLHUP) && (events & EPOLLOUT))
        result.error = flush_writes();
    // 串口已经断开
    if (result.error || (events & EPOLLHUP))
    {
        result.disconnected = true;
        close();
    }
    return result;
}

// 关闭串口并清理状态
// （输入：无；输出：无，清空队列、解码状态和期限）
void UartPort::close() noexcept
{
    if (fd_ < 0)
        return;
    epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd_, nullptr);
    tcsetattr(fd_, TCSANOW, &original_termios_);
    ::close(fd_);
    fd_ = -1;
    epoll_fd_ = -1;
    decoder_.reset();
    idle_deadline_.reset();
    candidate_deadline_.reset();
    send_queue_.clear();
    send_offset_ = 0;
    queued_bytes_ = 0;
}

/*
该文件作用：

通过 Linux 伪终端验证串口端口的双向收发、事件监听、超时及资源清理，并用受控写入覆盖短写和 I/O 错误。
*/

#include "gateway/UartPort.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <sys/epoll.h>
#include <unistd.h>

namespace {
using namespace message;
using Bytes = std::vector<std::uint8_t>;

int intercepted_fd = -1;
int write_step = 0;

// 检查测试条件，失败时输出诊断并退出。
//（输入：检查结果和说明；输出：无，失败时终止测试进程）
void check(bool pass, const char* description)
{
    if (!pass) {
        std::cerr << "FAIL: " << description << '\n';
        std::exit(1);
    }
}

// 创建并解锁 PTY，使测试可用主端模拟串口对端。
//（输入：无；输出：已打开的 PTY 主端 fd）
int open_master()
{
    const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    check(master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0, "create PTY");
    return master;
}

// 等待并核对事件是否来自预期串口。
//（输入：epoll fd、预期串口 fd 和等待超时毫秒数；输出：事件掩码，无事件时为 0）
std::uint32_t wait_events(int epoll_fd, int fd, int timeout)
{
    epoll_event event{};
    const int count = epoll_wait(epoll_fd, &event, 1, timeout);
    check(count >= 0 && (!count || event.data.fd == fd), "UART epoll dispatch");
    return count ? event.events : 0;
}

// 构造从 BCM 发给 Gateway 的心跳测试消息。
//（输入：消息序号；输出：心跳消息）
Message heartbeat(std::uint32_t seq)
{
    return {DeviceId::BCM_ECU, DeviceId::GATEWAY, MessageType::HEARTBEAT, seq, HeartbeatPayload{}};
}

// 通过 PTY 主端向待测串口送入字节。
//（输入：主端 fd、字节指针和长度；输出：无，写入失败时终止测试）
void send_bytes(int master, const std::uint8_t* data, std::size_t size)
{
    check(write(master, data, size) == static_cast<ssize_t>(size), "write PTY master");
}

// 在有限等待时间内从 PTY 主端读齐指定字节数。
//（输入：主端 fd 和目标长度；输出：收到的字节序列）
Bytes receive_bytes(int master, std::size_t size)
{
    Bytes bytes(size);
    std::size_t offset = 0;
    while (offset < size) {
        pollfd readable{master, POLLIN, 0};
        check(poll(&readable, 1, 1000) == 1, "PTY master read deadline");
        const auto count = read(master, bytes.data() + offset, size - offset);
        check(count > 0, "read PTY master");
        offset += static_cast<std::size_t>(count);
    }
    return bytes;
}
}  // namespace

extern "C" ssize_t __real_write(int fd, const void* data, size_t size);

// 为指定串口注入写入错误和短写，其余情况调用真实写入。
//（输入：目标 fd、待写缓冲区和长度；输出：已写字节数或失败状态）
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    if (fd == intercepted_fd) {
        switch (write_step++) {
            case 0: errno = EINTR; return -1;
            case 1: return __real_write(fd, data, std::min(size, std::size_t{3}));
            case 2: errno = EAGAIN; return -1;
            case 3: errno = EIO; return -1;
        }
    }
    return __real_write(fd, data, size);
}

// 通过 PTY 验证串口配置、收发、超时、队列与异常清理。
//（输入：无；输出：全部检查通过时返回 0，失败由检查函数退出）
int main()
{
    const int epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    check(epoll_fd >= 0, "create epoll");
    UartPort uart;
    int master = open_master();
    const std::string path = ptsname(master);
    check(!!uart.open(path, -1) && uart.fd() < 0, "failed ADD rolls back");
    check(!uart.open(path, epoll_fd), "open UART slave");
    termios settings{};
    check(tcgetattr(uart.fd(), &settings) == 0 &&
          cfgetispeed(&settings) == B115200 && cfgetospeed(&settings) == B115200 &&
          (settings.c_cflag & (CSIZE | PARENB | CSTOPB | CRTSCTS)) == CS8 &&
          !(settings.c_lflag & (ICANON | ECHO | ISIG)) &&
          !(settings.c_iflag & (IXON | IXOFF | IXANY)) &&
          (fcntl(uart.fd(), F_GETFL) & O_NONBLOCK), "raw nonblocking 115200 8N1");
    check(!wait_events(epoll_fd, uart.fd(), 0), "idle UART excludes EPOLLOUT");

    const auto start = UartPort::Clock::now();
    const auto receive = [&](UartPort::Clock::time_point time) {
        const auto events = wait_events(epoll_fd, uart.fd(), 1000);
        check(events & EPOLLIN, "UART readable");
        auto result = uart.handle_events(events, time);
        check(!result.disconnected, "UART stays open on read");
        return result.decoded;
    };
    const auto first = encode_uart_frame(heartbeat(1)).value();
    const auto second = encode_uart_frame(heartbeat(2)).value();
    send_bytes(master, first.data(), 6);
    check(receive(start).messages.empty(), "partial frame retained");
    Bytes tail(first.begin() + 6, first.end());
    tail.insert(tail.end(), second.begin(), second.end());
    send_bytes(master, tail.data(), tail.size());
    const auto glued = receive(start);
    check(glued.messages.size() == 2 && glued.messages[0].seq == 1 &&
          glued.messages[1].seq == 2, "split frame and glued frame recovered in order");

    auto broken = first;
    broken.back() ^= 1;
    broken.insert(broken.end(), second.begin(), second.end());
    send_bytes(master, broken.data(), broken.size());
    const auto recovered = receive(start);
    check(recovered.crc_errors == 1 && recovered.messages.size() == 1 &&
          recovered.messages[0].seq == 2, "CRC corruption resynchronizes");

    using namespace std::chrono_literals;
    const Bytes prefix{0xAA, 0x55, 0x04, 0x00};
    send_bytes(master, prefix.data(), prefix.size());
    receive(start);
    for (const auto elapsed : {150ms, 300ms, 450ms}) {
        const std::uint8_t byte = 0;
        send_bytes(master, &byte, 1);
        receive(start + elapsed);
        check(!uart.check_receive_timeout(start + elapsed).timeouts, "new bytes extend idle timeout");
    }
    check(uart.check_receive_timeout(start + 500ms).timeouts == 1, "candidate maximum age enforced");

    send_bytes(master, prefix.data(), prefix.size());
    receive(start + 600ms);
    send_bytes(master, second.data(), second.size());
    check(receive(start + 650ms).messages.empty(), "candidate blocks nested frame initially");
    check(!uart.check_receive_timeout(start + 800ms).timeouts, "idle clock refreshed");
    const auto timed_out = uart.check_receive_timeout(start + 850ms);
    check(timed_out.timeouts == 1 && timed_out.messages.size() == 1 &&
          timed_out.messages[0].seq == 2, "idle timeout recovers nested frame");

    Bytes expected = first;
    expected.insert(expected.end(), second.begin(), second.end());
    check(uart.enqueue(heartbeat(0)) == UartPort::QueueResult::invalid_message, "invalid frame rejected");
    check(uart.enqueue(heartbeat(1)) == UartPort::QueueResult::queued &&
          uart.enqueue(heartbeat(2)) == UartPort::QueueResult::queued, "two messages queued");
    auto events = wait_events(epoll_fd, uart.fd(), 1000);
    check(events & EPOLLOUT, "queue enables EPOLLOUT");
    intercepted_fd = uart.fd();
    check(!uart.handle_events(events, start + 850ms).disconnected && write_step == 3,
          "retry EINTR, record short write, yield at EAGAIN");
    intercepted_fd = -1;
    events = wait_events(epoll_fd, uart.fd(), 1000);
    check(events & EPOLLOUT, "short write keeps EPOLLOUT");
    check(!uart.handle_events(events, start + 850ms).disconnected, "resume pending frames");
    check(receive_bytes(master, expected.size()) == expected, "FIFO bytes without replay");
    check(!wait_events(epoll_fd, uart.fd(), 0), "drain disables EPOLLOUT");

    // 模拟控制超时先撤销未写出的帧，下一轮可写事件应关闭监听，避免事件循环空转。
    check(uart.enqueue(heartbeat(1)) == UartPort::QueueResult::queued, "queue before timeout");
    uart.discard_unsent();
    events = wait_events(epoll_fd, uart.fd(), 1000);
    check((events & EPOLLOUT) && !uart.handle_events(events, start + 850ms).disconnected,
          "handle writable after discard");
    check(!wait_events(epoll_fd, uart.fd(), 0), "discard disables EPOLLOUT");

    const auto capacity = UartPort::max_queued_bytes / first.size();
    for (std::size_t i = 0; i < capacity; ++i)
        check(uart.enqueue(heartbeat(1)) == UartPort::QueueResult::queued, "within 16 KiB");
    check(uart.enqueue(heartbeat(2)) == UartPort::QueueResult::full, "reject over 16 KiB");
    Bytes queued;
    for (std::size_t i = 0; i < capacity; ++i)
        queued.insert(queued.end(), first.begin(), first.end());
    for (std::size_t i = 0; i < capacity && !queued.empty(); ++i) {
        events = wait_events(epoll_fd, uart.fd(), 1000);
        check(events & EPOLLOUT, "queued capacity remains writable");
        check(!uart.handle_events(events, start + 850ms).disconnected, "capacity flush");
        std::uint8_t buffer[1024];
        for (ssize_t n; (n = read(master, buffer, sizeof(buffer))) > 0;) {
            const auto count = static_cast<std::size_t>(n);
            check(count <= queued.size() && std::equal(buffer, buffer + count, queued.begin()),
                  "full queue retains previously accepted frames");
            queued.erase(queued.begin(), queued.begin() + count);
        }
    }
    check(queued.empty(), "all accepted frames reached peer");

    check(uart.enqueue(heartbeat(1)) == UartPort::QueueResult::queued, "capacity restored after drain");
    intercepted_fd = uart.fd();
    write_step = 3;
    const auto fatal = uart.handle_events(EPOLLOUT, start + 850ms);
    intercepted_fd = -1;
    check(fatal.disconnected && fatal.error.value() == EIO && uart.fd() < 0, "fatal write closes UART");
    check(!uart.open(path, epoll_fd), "reopen after fatal error");
    close(master);
    events = wait_events(epoll_fd, uart.fd(), 1000);
    check(events & EPOLLHUP, "PTY hangup observed");
    check(uart.handle_events(events, start + 850ms).disconnected && uart.fd() < 0, "hangup closes UART");
    master = open_master();
    check(!uart.open(ptsname(master), epoll_fd), "reopen on replacement PTY");
    check(!wait_events(epoll_fd, uart.fd(), 0), "reopened link has no stale output");
    uart.close();
    uart.close();
    check(uart.enqueue(heartbeat(1)) == UartPort::QueueResult::closed, "closed link rejects messages");
    close(master);
    close(epoll_fd);
    std::cout << "PASS: PTY UART RX, TX, timeouts, capacity, epoll interest and cleanup\n";
}

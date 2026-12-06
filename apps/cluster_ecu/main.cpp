#include "message/MessageJsonCodec.h"
#include "protocol/TcpFrameCodec.h"
#include "protocol/TcpFrameDecoder.h"
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <limits>
#include <poll.h>
#include <variant>
#include <vector>
#include <sys/socket.h>
#include <unistd.h>

int main()
{
    // 1. 创建客户端fd
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;

    // 2. 绑定ip和端口
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(5000);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        close(fd);
        return 1;
    }

    // 设置fd状态：fcntl(文件描述符, 操作类型, 参数);
    const int flags = fcntl(fd, F_GETFL, 0);  // F_GETFL:获取 FD 状态标志; F_SETFL:设置 FD 的状态标志;
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) { //  O_NONBLOCK:非阻塞
        close(fd);
        return 1;
    }

    // 3. 创建心跳信息并发送
    message::Message heartbeat{message::DeviceId::CLUSTER_ECU,
        message::DeviceId::GATEWAY, message::MessageType::HEARTBEAT, 1,
        message::HeartbeatPayload{}};
    
    // 准备时间管理工具
    using Clock = std::chrono::steady_clock; // 单调时间
    using namespace std::chrono_literals;
    auto next_heartbeat = Clock::now();
    std::uint32_t seq = 1;
    std::vector<std::uint8_t> pending_frame; // 尚未发送完成的报文
    std::size_t offset = 0; // 当前报文已经成功发送的字节数
    bool draining = false; // 是否需要排空接收数据(全部接收数据，则为假)

    // 5. 接收信息
    TcpFrameDecoder decoder;
    std::uint8_t buffer[256];
    while (true) {
        const auto now = Clock::now();

        // 5.1 检查是否该发送心跳时间
        if (!draining && now >= next_heartbeat) {
            if (pending_frame.empty()) { 
                // 消息序列满了，关闭客户端
                if (seq == std::numeric_limits<std::uint32_t>::max()) { 
                    close(fd);
                    return 0;
                }
                // 序列号+1
                heartbeat.seq = seq++;
                // 序列化json
                const auto json = message::serialize_message(heartbeat);
                // tcp封装
                const auto frame = json ? encode_tcp_frame(*json) : std::nullopt;
                if (!frame) { close(fd); return 1; }
                pending_frame = *frame;
                offset = 0;
            }
            // 进入下一次心跳(把下一次心跳期限推进到未来，跳过已经错过的周期)
            do { next_heartbeat += 1s; } while (next_heartbeat <= now);
        }

        // 5.2 计算等待时间(为0计为0，非0则向上取整)
        const auto remaining = next_heartbeat - Clock::now();
        const auto wait_ms = remaining <= Clock::duration::zero() ? 0 : // 剩余数据是否为0
            std::chrono::ceil<std::chrono::milliseconds>(remaining).count(); // 将剩余时间转换成毫秒，并向上取整
        
        // 5.3 调用 poll()
            // 配置 pollfd：设置监听 fd 数组
        pollfd watched{ // pollfd watched(需要监听的文件描述符,希望监听哪些事件,实际发生了哪些事件)
            fd, 
            // 有发送数据，则socket为可写；无则可读
            static_cast<short>(POLLIN | (draining || pending_frame.empty() ? 0 : POLLOUT)), 
            0
        };
            // 调用 poll()（监听的 FD 数组，监听数量，最长等待毫秒）
        const int ready = poll(&watched, 1, draining ? -1 : static_cast<int>(wait_ms));
        if (ready < 0) { // poll 调用失败
            if (errno == EINTR) continue; 
            std::cerr << "poll failed: " << std::strerror(errno) << '\n';
            close(fd);
            return 1;
        }
        if (ready == 0) continue; // 等待超时，EINTR：系统调用被信号中断

        // 5.6 处理异常情况 (POLLERR:Socket 发生错误; POLLHUP:对端挂断连接; POLLNVAL:FD 无效)
        if (watched.revents & (POLLERR | POLLNVAL)) {
            close(fd);
            return 1;
        }
        if (watched.revents & POLLHUP) draining = true;
        
        // 5.4 发送心跳(当事件为可写)
        if (!draining && (watched.revents & POLLOUT)) {
            // 按字节发送
            while (offset < pending_frame.size()) {
                const ssize_t count = send(fd, pending_frame.data() + offset,
                                           pending_frame.size() - offset, MSG_NOSIGNAL);
                if (count < 0 && errno == EINTR) continue;
                if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
                if (count <= 0) { close(fd); return 1; }
                offset += static_cast<std::size_t>(count);
            }
            if (offset == pending_frame.size()) {
                pending_frame.clear();
                offset = 0;
                std::cout << "Cluster ECU heartbeat sent" << std::endl;
            }
        }

        // 5.5 接收STATUS (当事件为可写)
        if (watched.revents & (POLLIN | POLLHUP)) {
            const ssize_t count = recv(fd, buffer, sizeof(buffer), 0);
            if (count < 0 && errno == EINTR) continue;
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (count <= 0) { // 校验接收是否成功
                const bool complete = !decoder.has_pending_data();
                if (count < 0 || !complete) std::cerr << "receive failed or incomplete frame\n";
                close(fd);
                return count == 0 && complete ? 0 : 1;
            }
            // 解析报文
            const auto bodies = decoder.feed(buffer, static_cast<std::size_t>(count));
            if (!bodies) { std::cerr << "invalid TCP frame\n"; close(fd); return 1; }
            for (const auto& body : *bodies) {
                const auto received = message::deserialize_message(body);
                if (!received || received->dst_id != message::DeviceId::CLUSTER_ECU ||
                    received->msg_type != message::MessageType::STATUS ||
                    !std::holds_alternative<message::StatusPayload>(received->payload)) {
                    std::cerr << "invalid STATUS message\n";
                    close(fd);
                    return 1;
                }
                // 打印接收的消息
                const auto& status = std::get<message::StatusPayload>(received->payload);
                std::cout << "STATUS seq=" << received->seq << " speed_kmh=" << status.speed_kmh
                          << " rpm=" << status.rpm << " coolant_temp_c=" << status.coolant_temp_c << std::endl;
            }
            continue;
        }
    }
}

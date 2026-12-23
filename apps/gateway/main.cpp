/*
该文件作用：

启动 Gateway 并在同一 epoll 循环中分发 TCP、UART 和定时器事件。处理 TCP 和 UART 的设备管理，以及动力状态和 BCM 控制路由。
*/

#include "message/MessageJsonCodec.h"
#include "gateway/ConnectionManager.h"
#include "gateway/DeviceManager.h"
#include "gateway/TcpSender.h"
#include "gateway/UartPort.h"
#include <cstdlib>
#include "protocol/TcpFrameCodec.h"
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <cstdint>
#include <chrono>
#include <variant>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace {

// 保留现有文件状态标志并开启非阻塞模式。
//（输入：待配置的 fd；输出：配置是否成功）
bool set_nonblocking(int fd)
{
    // 读取 Socket 的属性
    const int flags = fcntl(fd, F_GETFL, 0);
    // 增加非阻塞属性
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

// 为设备标识选择日志中使用的名称。
//（输入：设备 ID；输出：设备名称，未知 ID 返回 Unknown）
const char* device_name(message::DeviceId id)
{
    switch (id) {
        case message::DeviceId::POWER_ECU: return "Power ECU";
        case message::DeviceId::BCM_ECU: return "BCM ECU";
        case message::DeviceId::CLUSTER_ECU: return "Cluster ECU";
        case message::DeviceId::GATEWAY: return "Gateway";
        case message::DeviceId::EXTERNAL_CLIENT: return "External Client";
    }
    return "Unknown";
}

// 为设备在线状态选择日志名称。
//（输入：设备状态；输出：状态名称，未知状态返回 UNKNOWN）
const char* state_name(DeviceState state)
{
    switch (state) {
        case DeviceState::ONLINE: return "ONLINE";
        case DeviceState::DEGRADED: return "DEGRADED";
        case DeviceState::OFFLINE: return "OFFLINE";
    }
    return "UNKNOWN";
}

// 把设备状态变化写入 Gateway 日志。
//（输入：含设备及前后状态的变更记录；输出：无，写入标准输出）
void log_state_change(const DeviceStateChange& change)
{
    std::cout << "State: " << device_name(change.id) << " "
              << (change.old_state ? state_name(*change.old_state) : "NONE")
              << " -> " << state_name(change.new_state) << std::endl;
}

// 为发动机状态选择日志名称。
//（输入：发动机状态；输出：状态名称，未知状态返回 UNKNOWN）
const char* engine_status_name(message::EngineStatus status)
{
    switch (status) {
        case message::EngineStatus::STOPPED: return "STOPPED";
        case message::EngineStatus::STARTING: return "STARTING";
        case message::EngineStatus::RUNNING: return "RUNNING";
        case message::EngineStatus::FAULT: return "FAULT";
    }
    return "UNKNOWN";
}

// 取消 TCP 客户端监听，记录断开并清理连接和设备状态。
//（输入：epoll fd、连接管理器、设备管理器和客户端 fd；输出：无，释放该连接）
void close_client(int epoll_fd, ConnectionManager& connections, DeviceManager& devices, int fd)
{
    // 找到设备对应的连接
    const Connection* connection = connections.find_by_fd(fd);
    if (!connection) return;
    const auto device_id = connection->device_id;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, nullptr) < 0) // 删除失败
        std::cerr << "epoll delete failed: " << std::strerror(errno) << '\n';
    if (device_id) {  // 删除连接
        devices.on_disconnected(*device_id);
        std::cout << "Disconnected: " << device_name(*device_id) << std::endl;
    }
    connections.remove_connection(fd);
    close(fd);
}

// 保存唯一在途控制请求。UART 序列号由网关分配，隔离不同 TCP 会话及迟到响应。
struct BcmControlRoute {
    int owner{-1}; // 请求方 TCP fd，断开后置为 -1
    std::uint32_t client_seq{}; // TCP 请求序号
    std::uint32_t uart_seq{}; // 最近分配的 UART 请求序号
    std::optional<UartPort::Clock::time_point> deadline; // 等待截止时间，有值表示在途
};

// 将控制结果送到原 TCP 连接（输入：事件循环、连接管理器、目标 fd、控制响应；输出：发送队列是否接受）
bool send_control_response(int epoll_fd, ConnectionManager& connections, int fd, const message::Message& response)
{
    const auto json = message::serialize_message(response);
    auto frame = json ? encode_tcp_frame(*json) : std::nullopt;
    return frame && queue_tcp_frame(epoll_fd, connections, fd, std::move(*frame));
}

// 构造网关生成的失败响应（输入：TCP 请求序号和失败原因；输出：明确标记来源的控制响应）
message::Message control_failure(std::uint32_t seq, const char* reason)
{
    return {message::DeviceId::GATEWAY, message::DeviceId::EXTERNAL_CLIENT,
            message::MessageType::CONTROL_RESP, seq,
            message::ControlRespPayload{message::ControlResult::FAILED, message::ErrorCode::EXECUTION_FAILED, reason}};
}

// 完成在途请求（输入：控制记录、响应及事件循环上下文；输出：无返回值，释放请求并回送仍连接的请求方）
void finish_control(BcmControlRoute& route, message::Message response, int epoll_fd,
                    ConnectionManager& connections, DeviceManager& devices)
{
    route.deadline.reset();
    response.seq = route.client_seq;
    if (route.owner >= 0 && !send_control_response(epoll_fd, connections, route.owner, response))
        close_client(epoll_fd, connections, devices, route.owner);
    route.owner = -1;
}

// 解码 TCP 字节，处理心跳注册，并按设备状态转发符合要求的 STATUS。
//（输入：epoll fd、两个管理器、连接及本次字节区间；输出：接收连接能否继续处理）
bool process_data(int epoll_fd, ConnectionManager& connections, DeviceManager& devices, int fd, Connection& connection,
                  UartPort& uart, BcmControlRoute& control,
                  const std::uint8_t* data, std::size_t size)
{
    // 获取数据并校验帧
    auto messages = connection.decoder.feed(data, size);
    if (!messages) {
        std::cerr << "protocol error: invalid frame\n";
        return false;
    }
    // 解析报文正文json
    for (const auto& body : *messages) {
        const auto received = message::deserialize_message(body);
        if (!received) {
            std::cerr << "message error: invalid JSON business message\n";
            return false;
        }
        // 信息为 HEARTBEAT 心跳
        if (received->msg_type == message::MessageType::HEARTBEAT) {
            // 校验 接收方 是否为网关
            if (received->dst_id != message::DeviceId::GATEWAY || // 接收对象不是网关
                !std::holds_alternative<message::HeartbeatPayload>(received->payload) || // 消息不是心跳
                (connection.device_id && *connection.device_id != received->src_id) || // 防止冒充
                (!connection.device_id && !connections.register_device(fd, received->src_id))) { // 未登记设备注册失败
                std::cerr << "protocol error: invalid device registration\n";
                return false;
            }
            // 校验成功，登记设备
            const auto now = DeviceManager::TimePoint::clock::now();
            if (devices.is_active(received->src_id)) {
                if (const auto change = devices.on_heartbeat(received->src_id, now))
                    log_state_change(*change);
                std::cout << "Heartbeat: " << device_name(received->src_id) << std::endl;
            } else {
                devices.on_registered(received->src_id, now);
                std::cout << "Registered: " << device_name(received->src_id) << std::endl;
            }
            continue;
        }
        if (!connection.device_id || *connection.device_id != received->src_id) {
            std::cerr << "protocol error: unregistered or mismatched source\n";
            return false;
        }
        if (received->src_id == message::DeviceId::EXTERNAL_CLIENT &&
            received->dst_id == message::DeviceId::BCM_ECU &&
            received->msg_type == message::MessageType::CONTROL_REQ) {
            const char* failure = nullptr;
            // 相同会话的重复序号仍由原请求完成，避免同一个序号产生两条响应。
            if (control.deadline && control.owner == fd && control.client_seq == received->seq)
                continue;
            if (control.deadline) {
                failure = "BCM_BUSY";
            } else if (uart.fd() < 0 || devices.state(message::DeviceId::BCM_ECU) != DeviceState::ONLINE) {
                failure = "BCM_UNAVAILABLE";
            } else if (control.uart_seq == UINT32_MAX) {
                failure = "BCM_SEQUENCE_EXHAUSTED";
            } else {
                auto request = *received;
                request.seq = ++control.uart_seq;
                if (uart.enqueue(request) == UartPort::QueueResult::queued) {
                    control.owner = fd;
                    control.client_seq = received->seq;
                    control.deadline = UartPort::Clock::now() + std::chrono::seconds(2);
                    continue;
                }
                if (uart.fd() < 0) {
                    if (const auto change = devices.on_disconnected(message::DeviceId::BCM_ECU))
                        log_state_change(*change);
                }
                failure = "BCM_UART_SEND_FAILED";
            }
            if (!send_control_response(epoll_fd, connections, fd, control_failure(received->seq, failure)))
                return false;
            continue;
        }
        // 校验 STATUS 消息
        std::cout << "Route target: " << device_name(received->dst_id) << '\n';
        if (received->msg_type != message::MessageType::STATUS ||
            received->src_id != message::DeviceId::POWER_ECU ||
            received->dst_id != message::DeviceId::CLUSTER_ECU ||
            !std::holds_alternative<message::StatusPayload>(received->payload)) {
            std::cerr << "message error: unexpected message type or device ID\n";
            return false;
        }
        // 获取发送方的状态
        const auto sender_state = devices.state(received->src_id);
        if (!sender_state || *sender_state == DeviceState::OFFLINE) {
            std::cerr << "route sender unavailable: " << device_name(received->src_id) << '\n';
            continue;
        }
        // 打印业务数据
        const auto& status = std::get<message::StatusPayload>(received->payload);
        std::cout << "STATUS: speed_kmh=" << status.speed_kmh
                  << ", rpm=" << status.rpm
                  << ", coolant_temp_c=" << status.coolant_temp_c
                  << ", engine_status=" << engine_status_name(status.engine_status) << '\n';

        // 网关 转发至 目标id
        const auto target_fd = connections.find_fd_by_device(received->dst_id);
        // 校验目标 id
        const auto target_state = devices.state(received->dst_id);
        if (!target_fd || !connections.find_by_fd(*target_fd) ||
            !target_state || *target_state == DeviceState::OFFLINE) {
            std::cerr << "route target unavailable: " << device_name(received->dst_id) << '\n';
            continue;
        }
        // 将转发的信息 json序列化
        const auto json = message::serialize_message(*received);
        // 封装
        const auto frame = json ? encode_tcp_frame(*json) : std::nullopt;
        if (!frame) {
            std::cerr << "message error: forwarding encoding failed\n";
            return false;
        }
        // 发送
#ifdef GATEWAY_TEST_FAIL_CLUSTER_ONCE
        static bool fail_cluster_once = true;
        const bool sent = fail_cluster_once && received->dst_id == message::DeviceId::CLUSTER_ECU
            ? (fail_cluster_once = false) : queue_tcp_frame(epoll_fd, connections, *target_fd, *frame);
#else
        const bool sent = queue_tcp_frame(epoll_fd, connections, *target_fd, *frame);
#endif
        if (!sent) {
            std::cerr << "route target send failed: " << device_name(received->dst_id) << '\n';
            close_client(epoll_fd, connections, devices, *target_fd);
        }
    }
    return true;
}

// 接收 UartPort 返回的解码结果，记录成功解析的消息和异常统计
//（输入：本批 UART 解码结果、设备管理器、控制记录和 TCP 事件循环上下文；输出：无返回值，更新 BCM 心跳并记录日志）
void handle_uart_messages(const UartDecodeResult& result, DeviceManager& devices, BcmControlRoute& control,
                          int epoll_fd, ConnectionManager& connections)
{
    for (const auto& message : result.messages) {
        std::cout << "UART received: src=" << device_name(message.src_id)
                  << " dst=" << device_name(message.dst_id)
                  << " type=" << static_cast<unsigned>(message.msg_type)
                  << " seq=" << message.seq << std::endl;
        if (message.src_id == message::DeviceId::BCM_ECU &&
            message.dst_id == message::DeviceId::EXTERNAL_CLIENT &&
            message.msg_type == message::MessageType::CONTROL_RESP &&
            control.deadline && message.seq == control.uart_seq &&
            UartPort::Clock::now() < *control.deadline) {
            finish_control(control, message, epoll_fd, connections, devices);
        }
        // UART 编解码器已检查 CRC、序列号和载荷。这里只接受 BCM 发给网关的心跳。
        if (message.src_id != message::DeviceId::BCM_ECU ||
            message.dst_id != message::DeviceId::GATEWAY ||
            message.msg_type != message::MessageType::HEARTBEAT)
            continue;

        const auto now = DeviceManager::TimePoint::clock::now();
        if (!devices.is_active(message.src_id)) {
            log_state_change(devices.on_registered(message.src_id, now));
        } else if (const auto change = devices.on_heartbeat(message.src_id, now)) {
            log_state_change(*change);
        }
    }
    if (result.invalid_lengths || result.crc_errors || result.invalid_messages || result.timeouts) {
        std::cerr << "UART decode: lengths=" << result.invalid_lengths
                  << " crc=" << result.crc_errors << " messages=" << result.invalid_messages
                  << " timeouts=" << result.timeouts << '\n';
    }
}

}  // namespace

// 初始化通信资源，在同一事件循环处理 TCP、UART 和定时器。
//（输入：无函数参数，可通过环境变量指定串口路径；输出：进程退出状态）
int main()
{
    // 1、创建TCP通信Socket套接字
    // (使用 IPv4, 使用面向字节流的 TCP, 自动选择对应协议)
    const int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { // 创建失败，会返回负数
        // 校验socket是否成功
        std::cerr << "socket failed: " << std::strerror(errno) << '\n';
        return 1;
    }
    if (!set_nonblocking(server_fd)) { // 校验是否非阻塞
        std::cerr << "fcntl failed: " << std::strerror(errno) << '\n';
        close(server_fd);
        return 1;
    }

    // 2. 绑定IP和端口
    // 创建IP和端口
    sockaddr_in address{};
    address.sin_family = AF_INET; //使用 IPv4
    address.sin_port = htons(5000); //设置端口 5000
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); //设置 IP 为 127.0.0.1
    const int reuse_address = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address)) < 0) {
        std::cerr << "setsockopt failed: " << std::strerror(errno) << '\n';
        close(server_fd);
        return 1;
    }
    // 绑定服务器socket与ip端口
    if (bind(server_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        std::cerr << "bind failed: " << std::strerror(errno) << '\n';
        close(server_fd);
        return 1;
    }

    // 3、开始监听
    if (listen(server_fd, SOMAXCONN) < 0) {
        std::cerr << "listen failed: " << std::strerror(errno) << '\n';
        close(server_fd);
        return 1;
    }

    // 4. 创建 epoll 实例
    const int epoll_fd = epoll_create1(EPOLL_CLOEXEC); // epoll_fd：管理需要监听的 Socket 及其事件
    if (epoll_fd < 0) {
        std::cerr << "epoll_create1 failed: " << std::strerror(errno) << '\n';
        close(server_fd);
        return 1;
    }

    // 5. 将 server_fd 注册到 epoll
    epoll_event server_event{};
    server_event.events = EPOLLIN; // 监听可读事件
    server_event.data.fd = server_fd;
    // epoll_ctl：管理 epoll 的监听列表
    // EPOLL_CTL_ADD：添加 FD 到监听列表
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, server_fd, &server_event) < 0) {
        std::cerr << "epoll_ctl failed: " << std::strerror(errno) << '\n';
        close(epoll_fd);
        close(server_fd);
        return 1;
    }

    // 创建定时器 timer_fd (单调时间，开启非阻塞与 )
    const int timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    // 创建定时器失败
    if (timer_fd < 0) { 
        std::cerr << "timerfd_create failed: " << std::strerror(errno) << '\n';
        close(epoll_fd);
        close(server_fd);
        return 1;
    }

    // 设置定时器周期
    itimerspec interval{};
    interval.it_value.tv_nsec = 100000000; // 多久后触发第一次
    interval.it_interval.tv_nsec = 100000000; // 以后触发的间隔

    // 注册入epoll 
    epoll_event timer_event{}; // 创建 事件登记表
    timer_event.events = EPOLLIN; // 监听timer_fd
    timer_event.data.fd = timer_fd; // epoll有事件所通知的事件fd 

    // 校验定时器成功 与 是否加入 epoll事件之中 
    if (timerfd_settime(timer_fd, 0, &interval, nullptr) < 0 || // 正式启动并配置定时器
        epoll_ctl(epoll_fd, EPOLL_CTL_ADD, timer_fd, &timer_event) < 0) {
        std::cerr << "timerfd setup failed: " << std::strerror(errno) << '\n';
        close(timer_fd);
        close(epoll_fd);
        close(server_fd);
        return 1;
    }

    UartPort uart;
    const char* uart_path = std::getenv("GATEWAY_UART_DEVICE");
    std::optional<UartPort::Clock::time_point> retry_at; // 下次允许打开配置路径的时间
    std::error_code last_open_error; // 连续相同的打开错误只记录一次

    // 尝试打开已配置的串口（输入：无；输出：无返回值，成功后取消重试，失败后延迟一秒）
    const auto open_uart = [&] {
        const auto error = uart.open(uart_path, epoll_fd);
        if (error) {
            if (error != last_open_error)
                std::cerr << "UART open failed for " << uart_path << ": " << error.message()
                          << " (retrying every 1s)" << std::endl;
            last_open_error = error;
            retry_at = UartPort::Clock::now() + std::chrono::seconds(1);
            return;
        }
        last_open_error.clear();
        retry_at.reset();
        std::cout << "UART listening on " << uart_path << std::endl;
    };
    if (uart_path && *uart_path)
        open_uart();

    ConnectionManager connections;
    DeviceManager devices;
    BcmControlRoute control;
    std::cout << "Gateway listening on 127.0.0.1:5000" << std::endl;
    // 4、接受客户端连接
    // server_fd：负责监听客户端连接
    // client_fd：负责与已经连接的客户端通信
    // 5、接收数据
    epoll_event events[64];
    while (true) {
        // 等待监听FD发生事件(判断谁有没有客户端发消息)
        const int ready = epoll_wait(epoll_fd, events, 64, -1);
        // 返回本次有多少个 FD 发生了事件
        if (ready < 0) {
            if (errno == EINTR) continue;
            std::cerr << "epoll_wait failed: " << std::strerror(errno) << '\n';
            break;
        }

        // 遍历发生的 FD 事件
        bool timer_elapsed = false;
        for (int i = 0; i < ready; ++i) {
            const int fd = events[i].data.fd; // 当前事件连接的索引fd

            // 若 定时器 定时触发
            if (fd == timer_fd) {
                // 读取定时器到期多少次
                std::uint64_t expirations; // expirations 记录的是定时器到期次数
                const ssize_t count = read(timer_fd, &expirations, sizeof(expirations)); 
                // 判断是否读取成功
                if (count == sizeof(expirations)) { // read读取次数 == 到期次数
                    timer_elapsed = true; // 本轮 epoll 事件中，定时器已经触发，稍后需要检查 UART 接收超时
                    // 加载所有状态变化的设备
                    for (const auto& change : devices.check_timeouts(std::chrono::steady_clock::now()))
                        log_state_change(change);
                } else if (count < 0 && errno != EAGAIN && errno != EINTR) { // 读取失败
                    std::cerr << "timerfd read failed: " << std::strerror(errno) << '\n';
                }
                continue;
            }

            // 若服务器发出事件，此时fd对应服务器的
            if (fd == server_fd) {
                while (true) {
                    // 开始监听
                    const int client_fd = accept(server_fd, nullptr, nullptr);
                    if (client_fd < 0) { // 监听失败
                        if (errno == EINTR) continue; // EINTR：操作被信号中断，重新执行 accept
                        if (errno != EAGAIN && errno != EWOULDBLOCK)
                            std::cerr << "accept failed: " << std::strerror(errno) << '\n';
                        break;
                    }
                    // accept设置为非阻塞
                    if (!set_nonblocking(client_fd)) {
                        std::cerr << "client fcntl failed: " << std::strerror(errno) << '\n';
                        close(client_fd);
                        continue;
                    }
                    // 连接加入 ConnectionManager
                    if (!connections.add_connection(client_fd)) {
                        // 把 accept客户端 FD 添加到 connections_by_fd_ 映射表中
                        std::cerr << "add_connection failed\n";
                        close(client_fd);
                        continue;
                    }
                    // 创建 accept客户端 事件结构体
                    epoll_event client_event{};
                    client_event.events = EPOLLIN | EPOLLRDHUP;
                    client_event.data.fd = client_fd;
                    // 将 accept客户端 加入 epoll
                    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, client_fd, &client_event) < 0) {
                        std::cerr << "client epoll_ctl failed: " << std::strerror(errno) << '\n';
                        connections.remove_connection(client_fd);
                        close(client_fd);
                    }
                }
                continue;
            }
            // 若不是服务器发生事件，而是其余客户但发出
            // 1.查找对应时间对应的连接

            // 若事件为串口的fd
            if (fd == uart.fd()) {
                // 处理串口事件
                const auto result = uart.handle_events(events[i].events, UartPort::Clock::now());
                // 处理解码结果
                handle_uart_messages(result.decoded, devices, control, epoll_fd, connections);
                // 处理断开
                if (result.disconnected) {
                    if (control.deadline)
                        finish_control(control, control_failure(control.client_seq, "BCM_UART_DISCONNECTED"),
                                       epoll_fd, connections, devices);
                    // UartPort 已处理串口关闭。这里只撤销 BCM 在线管理的接入身份。
                    if (const auto change = devices.on_disconnected(message::DeviceId::BCM_ECU))
                        log_state_change(*change);
                    std::cerr << "UART disconnected";
                    if (result.error) std::cerr << ": " << result.error.message();
                    std::cerr << '\n';
                }
                continue;
            }
            // 若是TCP客户端的fd
            Connection* connection = connections.find_by_fd(fd);
            if (!connection) continue;
            bool disconnect = false;
            std::uint8_t buffer[256];
            if (events[i].events & EPOLLIN) while (true) {
                // recv()用于接收数据
                const ssize_t count = recv(fd, buffer, sizeof(buffer), 0);
                if (count > 0) { // 接收成功
                    if (!process_data(epoll_fd, connections, devices, fd, *connection, uart, control, buffer, static_cast<std::size_t>(count))) {
                        disconnect = true;
                        break;
                    }
                } else if (count == 0) { // 接收成功，但客户端断开连接，检查报文完整
                    // 客户端断开连接后，是否存在未处理完的报文数据
                    // 接收异常
                    if (connection->decoder.has_pending_data())
                        std::cerr << "protocol error: incomplete frame at disconnect\n";
                    else
                        std::cout << "Client disconnected\n";
                    disconnect = true;
                    break;
                } else { // 接收失败
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    std::cerr << "recv failed: " << std::strerror(errno) << '\n';
                    disconnect = true;
                    break;
                }
            }
            if (!disconnect && (events[i].events & EPOLLOUT) &&
                !flush_tcp_frames(epoll_fd, *connection, fd)) {
                std::cerr << "send failed: " << std::strerror(errno) << '\n';
                disconnect = true;
            }
            // 判断客户端是否发生异常或断开
            if (events[i].events & (EPOLLERR | EPOLLHUP | EPOLLRDHUP)) {
                if (!disconnect && connection->decoder.has_pending_data())
                    std::cerr << "protocol error: incomplete frame at disconnect\n";
                disconnect = true;
            }
            // 清理客户端连接
            if (disconnect) {
                if (control.owner == fd)
                    control.owner = -1;
                close_client(epoll_fd, connections, devices, fd);
            }
        }
        // 在整批事件处理完后统一检查关闭状态，覆盖串口挂断和入队时监听更新失败。
        // 延后打开也避免本批旧事件被分派给复用相同 fd 的新串口。
        if (uart_path && *uart_path && uart.fd() < 0) {
            const auto now = UartPort::Clock::now();
            if (!retry_at)
                retry_at = now + std::chrono::seconds(1);
            else if (timer_elapsed && now >= *retry_at)
                open_uart();
        }
        if (timer_elapsed) {
            const auto now = UartPort::Clock::now();
            handle_uart_messages(uart.check_receive_timeout(now), devices, control, epoll_fd, connections);
            if (control.deadline && now >= *control.deadline) {
                uart.discard_unsent();
                finish_control(control, control_failure(control.client_seq, "BCM_TIMEOUT"),
                               epoll_fd, connections, devices);
            }
        }
    }
    uart.close();
    close(timer_fd);
    close(epoll_fd);
    close(server_fd);
    return 1;
}

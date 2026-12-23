# ECU 通信与诊断网关

本项目用 Linux Gateway 连接动力 ECU、仪表 ECU 和 STM32 车身控制器（BCM），用于验证 ECU 消息的传输、转发和诊断观察。Power 和 Cluster 有命令行及 Qt 模拟端，BCM 在野火 STM32F103 指南者开发板上用三个 LED 模拟车灯。

## 系统架构

```mermaid
flowchart LR
    P["Power ECU<br/>命令行或 Qt 模拟端"]
    G["Linux Gateway"]
    C["Cluster ECU<br/>命令行或 Qt 模拟端"]
    B["STM32 BCM"]
    M["Qt 监控台"]
    P -->|"TCP 心跳、STATUS"| G
    C -->|"TCP 心跳"| G
    G -->|"TCP STATUS"| C
    B -->|"UART 心跳、控制反馈的接收与日志"| G
    G -->|"UART CONTROL_REQ"| B
    M <-->|"TCP CONTROL_REQ / CONTROL_RESP"| G
    G -->|"日志文件"| M
```

| 模块 | 技术和当前功能 |
| --- | --- |
| Linux Gateway | C++17、POSIX Socket、epoll、timerfd、nlohmann/json。处理多个 TCP 连接，校验注册身份，检查心跳和设备状态，将符合条件的 Power STATUS 转给 Cluster。UART 端口提供非阻塞收发和增量解帧，主程序记录接收结果 |
| Power 和 Cluster | 动力端发送周期心跳和状态，仪表端发送周期心跳并接收状态 |
| BCM | C、STM32F103VE、STM32CubeMX、HAL、Keil MDK。USART1 使用循环 DMA 接收，固件发送周期心跳，并支持串口控制 LED |
| Qt 上位机 | Qt 6 Widgets、Network。提供 Power 和 Cluster 模拟窗口与日志监控，协议调试可预览报文，BCM 页面支持本地演示 |

TCP 使用 4 字节大端长度前缀，长度只统计 JSON 正文，正文上限 4096 字节。UART 使用 `AA 55` 同步、2 字节大端业务长度和高字节先发的 CRC-16/MODBUS，可处理分段和连续帧。PCB 或串口接线调试时，可查 [UART 字段速查表](docs/10.%20UART二进制字段速查表.md)。

## 仓库结构

```text
apps/                     Gateway、Power ECU、Cluster ECU 入口
include/                  网关和协议公共头文件
src/                      设备管理、通信及消息编解码
tests/                    Linux 单元和集成测试
docs/                     系统与通信协议文档
qt_upper/                 Qt 监控和模拟端，独立构建
firmware/BCM_STM32/       BCM 唯一维护目录，含 Keil 工程和 CubeMX 配置
  Core/Inc/、Core/Src/    main、uart_rx、uart_protocol、bcm_app 和外设代码
CMakeLists.txt            Linux 构建配置
```

## 构建和运行

在 Ubuntu 24.04 或具备相应依赖的 Linux 环境中构建。以下命令从仓库根目录运行。

```bash
sudo apt install build-essential cmake ninja-build nlohmann-json3-dev python3
cmake -S . -B build -G Ninja
cmake --build build
./build/gateway
```

Gateway 监听 `127.0.0.1:5000`。在两个独立终端先运行 `./build/cluster_ecu`，再运行 `./build/power_ecu`，观察设备注册、心跳和 STATUS 转发。模拟端需能访问同一回环地址。需要接入串口时，停止当前 Gateway 并指定 Linux 可打开的串口设备，例如：

```bash
GATEWAY_UART_DEVICE=/dev/ttyUSB0 ./build/gateway
```

Qt 程序单独构建，启动、日志跟读和测试方法见 [Qt 上位机说明](qt_upper/README.md)。

STM32 用 Keil 打开 [bcm_firmware.uvprojx](firmware/BCM_STM32/MDK-ARM/bcm_firmware.uvprojx)，编译 `bcm_firmware` 目标，再通过 ST-Link 以 SWD 烧录。工具链、引脚和控制测试步骤见 [BCM 子工程说明](firmware/BCM_STM32/README.md)。

## 项目进度

- **已完成**：TCP 多连接、设备注册与心跳检测、Power 到 Cluster 的状态转发、Linux 串口收发与解帧、Qt 模拟和日志查看。
- **BCM 单板已验收**：USART1 循环 DMA（IDLE、HT、TC）、软件 FIFO、状态机解帧、CRC-16/MODBUS、200 ms 接收超时、三色 LED 控制、CONTROL_RESP 和周期心跳均已实现。模块化重构后，项目开发者已手动完成实体板卡回归。
- **BCM 控制链路**：Qt 以外部客户端身份经 TCP 发送控制，Gateway 转发至 UART 并匹配 BCM 响应。实体系统联调待验收。

固件由 `uart_rx` 将接收字节写入 FIFO，`main` 取出后交给 `uart_protocol` 解析。合法请求回调 `bcm_app` 执行灯光控制并发送反馈，主循环还负责检查超时和调用心跳任务。后续固件开发和版本管理统一在 [firmware/BCM_STM32](firmware/BCM_STM32/) 进行。

配置串口后，Gateway 在启动打开失败或断开时每约 1 秒重试原路径。断开会将 BCM 标记离线并结束在途控制，重新打开后由第一条合法心跳登记上线。串口保持连接时，约 3 秒无心跳降级、6 秒离线，恢复需要间隔不超过 3 秒的两次合法心跳。Qt 监控台通过 Gateway 日志显示状态变化。

## 测试与联调

```bash
ctest --test-dir build --output-on-failure
./build/tcp_frame_codec_test
./build/tcp_frame_decoder_test
./build/message_json_codec_test
./build/connection_manager_test
./build/device_manager_test
./build/tcp_sender_test
./build/uart_frame_codec_test
```

CTest 注册三个 Linux PTY 测试，覆盖串口收发、半帧恢复、BCM 控制和多次断线重连。其他 C++ 测试直接执行。本次固件同步后运行了 2 项 PTY 测试、7 个独立 C++ 测试和 7 个 TCP 集成脚本，均通过。UART 编解码单测核对标准 CRC 向量、四类业务帧和错误恢复。TCP 的 Python 用例位于 [tests](tests/)，覆盖注册、路由、心跳、超时和发送失败，可按各脚本接收的参数传入 `build/` 下的可执行程序。PTY 用例使用虚拟串口。单板实测范围见 [BCM 验收记录](firmware/BCM_STM32/README.md#单板验收与系统进度)。

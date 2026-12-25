# 基于嵌入式 Linux 的汽车 ECU 通信与诊断网关系统

Linux Gateway 连接动力 ECU、仪表 ECU 和 STM32 车身控制器（BCM）。项目可以在 Linux 或 WSL 中运行，用于观察设备注册、心跳超时、跨协议转发和控制响应。

- **体验动力数据转发**。用 Power 模拟车速、转速、水温和发动机状态，在 Cluster 仪表上查看变化。只需一台电脑。
- **验证车灯控制**。接入 STM32F103 开发板后，用 Qt 监控台或 Python 客户端控制红、绿、蓝三盏 LED，并核对 BCM 的执行结果。

[快速启动](#快速启动) · [WSL 串口与日常联调](docs/17.%20WSL%20挂载%20USB%20串口设备操作手册.md) · [Qt 软件架构](docs/18.%20Qt上位机软件架构说明.md) · [通信机制](docs/19.%20Qt上位机与Gateway通信机制说明.md)

![Qt 监控台的设备监控页](qt_upper/screenshots/monitor/devices.png)

[通信拓扑](qt_upper/screenshots/monitor/network.png) · [通信记录](qt_upper/screenshots/monitor/traffic.png) · [协议预览](qt_upper/screenshots/monitor/protocol.png) · [灯光控制](qt_upper/screenshots/monitor/control.png) · [动力模拟台](qt_upper/screenshots/power.png) · [数字仪表](qt_upper/screenshots/cluster.png)

## 系统架构

```mermaid
flowchart LR
    P["Power ECU · 01"] -->|TCP 心跳和 STATUS| G["Linux Gateway · 04"]
    C["Cluster ECU · 03"] -->|TCP 心跳| G
    G -->|TCP STATUS| C
    M["Qt 监控台 · 05"] -->|TCP 心跳和 CONTROL_REQ| G
    G -->|TCP CONTROL_RESP| M
    G -->|UART 控制请求| B["STM32 BCM · 02"]
    B -->|UART 心跳和控制响应| G
    G -.->|标准输出和错误输出| T["tee"]
    T -.->|写入日志| L["/tmp/ecu-gateway.log"]
    L -.->|跟读设备状态| M
```

Gateway 使用 C++17、POSIX Socket、epoll 和 timerfd，在同一个事件循环中处理 TCP、UART 和超时。TCP 服务监听 `127.0.0.1:5000`，所有客户端都应能访问该回环地址。

| 设备 | 运行程序 | 职责 |
| --- | --- | --- |
| Power · 01 | `power_gui` 或 `power_ecu` | 周期发送心跳，向 Cluster 上报动力数据 |
| BCM · 02 | STM32 固件 | 通过 USART1 发送心跳、执行灯控并回复结果 |
| Cluster · 03 | `cluster_gui` 或 `cluster_ecu` | 周期发送心跳，接收 Gateway 转发的动力数据 |
| Gateway · 04 | `gateway` | 登记设备、维护在线状态、转发 STATUS、关联 TCP 和 UART 控制序号 |
| External Client · 05 | `ecu_monitor` 或 `bcm_control_test.py` | 向 BCM 发起灯控请求并接收响应 |

三个 Qt 窗口是独立进程，各自连接 Gateway。同一设备 ID 同时只能登记一个客户端。切换图形版、命令行版或 Python 客户端前，先退出对应的旧程序。

## 快速启动

以下命令适用于 Ubuntu 24.04 和 WSL Ubuntu 24.04。每个新终端都从仓库根目录执行。使用 Qt 窗口需要可用的图形环境，例如 WSLg。

### 1. 构建 Linux 程序

```bash
sudo apt update
sudo apt install build-essential cmake ninja-build nlohmann-json3-dev python3
cmake -S . -B build -G Ninja
cmake --build build -j 4
```

使用图形界面时，再安装 Qt 6.4 及以上版本的开发组件并构建三个窗口。先构建 Gateway，Qt 配置阶段才能自动找到它并登记串口联测。

```bash
sudo apt install qt6-base-dev fonts-noto-cjk
cmake -S qt_upper -B qt_upper/build -G Ninja
cmake --build qt_upper/build -j 4
```

### 2. 在终端 1 启动 Gateway

根据是否接入开发板，选择下面一条启动命令。保持当前终端运行。

**只测试 Power 到 Cluster 的 TCP 转发**，可直接启动。

```bash
stdbuf -oL -eL ./build/gateway 2>&1 | tee /tmp/ecu-gateway.log
```

**接入 STM32 BCM**，先给已烧录固件的开发板上电。WSL 用户按 [串口挂载手册](docs/17.%20WSL%20挂载%20USB%20串口设备操作手册.md) 接入 CH340，确认设备节点后再启动。

```bash
ls -l /dev/ttyUSB*
GATEWAY_UART_DEVICE=/dev/ttyUSB0 stdbuf -oL -eL ./build/gateway 2>&1 | tee /tmp/ecu-gateway.log
```

把 `/dev/ttyUSB0` 替换为实际设备名。Gateway 自动配置 115200、8N1。终端应显示 `Gateway listening on 127.0.0.1:5000`。接入实板后，等待 `State: BCM ECU NONE -> ONLINE`。

### 3. 在终端 2 启动 Qt 窗口

```bash
./qt_upper/build/ecu_monitor /tmp/ecu-gateway.log &
./qt_upper/build/cluster_gui &
./qt_upper/build/power_gui &
```

1. 监控台自动连接。确认终端 1 出现 `Registered: External Client`。
2. 在 Cluster 点击“连接 Gateway”，再在 Power 点击同名按钮。检查两台设备的注册日志。
3. 在 Power 修改车速，点击“立即上报 STATUS”或勾选自动上报。观察 Cluster 表盘和通信记录。停止上报约 3 秒后，仪表会将旧数据灰显。
4. 接入 BCM 后，在监控台“设备控制”页依次开关近光灯、远光灯和示宽灯，核对响应及实板红、绿、蓝灯。

**只有命令行环境时**，在两个独立终端依次运行 `./build/cluster_ecu`、`./build/power_ecu`。命令行模拟端自动连接，在 Cluster 终端查看收到的 STATUS。结束时关闭图形窗口，在各前台进程所在终端按 Ctrl+C。

## 独立验证 BCM 灯控

保持接入串口的 Gateway 运行，退出占用 05 身份的 Qt 监控台。在另一个终端运行 [Python 测试客户端](tools/bcm_control_test.py)。只需 Python 标准库，Power 和 Cluster 可以保持关闭。

```bash
python3 tools/bcm_control_test.py
```

| 菜单开启 / 关闭 | 协议灯型 | 开发板 LED |
| --- | --- | --- |
| `1` / `2` | `LOW_BEAM` | 红灯 PB5 |
| `3` / `4` | `HIGH_BEAM` | 绿灯 PB0 |
| `5` / `6` | `POSITION` | 蓝灯 PB1 |

输入 `0` 退出。脚本通过 TCP 将请求交给 Gateway，串口由 Gateway 独占。核对响应来源 02、请求序号、`SUCCESS` 和错误码 0，同时观察 LED。灯态显示依据最近一次成功回执，实际发光情况需要现场确认。

固件面向野火 STM32F103 指南者开发板。用 Keil MDK 打开 [bcm_firmware.uvprojx](firmware/BCM_STM32/MDK-ARM/bcm_firmware.uvprojx)，编译 `bcm_firmware` 目标，通过 ST-Link 使用 SWD 烧录。接线、循环 DMA、软件 FIFO 和单板验收范围见 [BCM 固件说明](firmware/BCM_STM32/README.md)。

## 通信与故障定位

**监控台通过 TCP 收发控制报文，通过日志判断设备状态。** 启动命令中的 `tee` 将 Gateway 输出写入文件。监控台从文件末尾跟读，确认 05 登记且 BCM 在线后才开放灯控按钮。协议调试页仅生成 JSON 预览。

| 现象 | 优先检查 |
| --- | --- |
| 5000 端口被占用 | 用 `ss -ltnp 'sport = :5000'` 查看已有 Gateway 或测试进程 |
| TCP 已连接，灯控按钮仍灰显 | 核对 `tee` 与监控台使用的日志路径，检查最新的 External Client、BCM 心跳及是否有请求正在等待 |
| Cluster 在线但仪表灰显 | 检查 Power 是否正在上报 STATUS。心跳和动力数据分别计时 |
| 返回 `BCM_UNAVAILABLE` | 查看串口节点、访问权限和 BCM 在线状态。串口断开后 Gateway 约每秒重试原路径 |
| 返回 `BCM_TIMEOUT` | Gateway 等待 BCM 回包约 2 秒超时。Qt 和 Python 各自等待 TCP 响应的上限为 4 秒，结合实灯判断动作是否已执行 |

设备保持连接时，Gateway 在最后一次心跳后约 3 秒标记 DEGRADED，6 秒标记 OFFLINE。恢复需要两次间隔不超过 3 秒的合法心跳。监控台失去日志依据时可显示“未知”。

TCP 使用 4 字节大端长度前缀，UTF-8 JSON 正文上限 4096 字节。UART 使用 `AA 55` 帧头、2 字节大端业务长度和高字节先发的 CRC-16/MODBUS。Gateway 为串口请求分配独立序号，回送 TCP 时恢复客户端序号。详见 [UART 字段速查表](docs/10.%20UART二进制字段速查表.md) 和 [控制调用链](docs/19.%20Qt上位机与Gateway通信机制说明.md)。

## 测试与验收

先退出运行中的 Gateway 和各客户端，释放本机 5000 端口。完成对应构建后，在仓库根目录执行。

```bash
ctest --test-dir build --output-on-failure
ctest --test-dir qt_upper/build --output-on-failure
QT_QPA_PLATFORM=offscreen ./qt_upper/build/link_test ./build/gateway qt_upper/build/link-shots
```

- Linux CTest 使用伪终端（PTY）验证串口收发、半帧恢复、控制响应和断线重连。
- Qt CTest 覆盖日志解析、窗口启动、日志跟读，并在配置时找到 Gateway 的情况下加入 PTY 联测。单独运行的 `link_test` 检查动力上报、超时恢复和重连。
- [tests/](tests/) 中还包含 TCP 注册、路由、心跳和故障场景的 Python 集成脚本。

<details>
<summary>单独运行 Linux C++ 单元测试</summary>

```bash
./build/tcp_frame_codec_test
./build/tcp_frame_decoder_test
./build/message_json_codec_test
./build/connection_manager_test
./build/device_manager_test
./build/tcp_sender_test
./build/uart_frame_codec_test
```

</details>

按仓库现有验收记录，BCM 单板已完成实板回归，跨链路控制已通过 PTY 验证。Qt、Gateway、CH340 与真实 BCM 的完整联调仍待实板验收。上方监控台截图来自 PTY 联测。

## 源码与文档导航

| 目录 | 阅读入口 |
| --- | --- |
| [apps/](apps/) | [Gateway 主循环](apps/gateway/main.cpp)、[动力端](apps/power_ecu/main.cpp)、[仪表端](apps/cluster_ecu/main.cpp) |
| [include/](include/) · [src/](src/) | 设备与连接管理、TCP 分帧、JSON 编解码、UART 收发 |
| [qt_upper/](qt_upper/) | [Qt 构建与测试](qt_upper/README.md)、[监控台](qt_upper/Monitor.cpp)、[模拟 ECU](qt_upper/Ecu.cpp) |
| [firmware/BCM_STM32/](firmware/BCM_STM32/) | STM32CubeMX 配置、Keil 工程和 [BCM 业务代码](firmware/BCM_STM32/Core/Src/bcm_app.c) |
| [tests/](tests/) · [qt_upper/tests/](qt_upper/tests/) · [tools/](tools/) | Linux 测试、Qt 联测与独立灯控客户端 |
| [docs/](docs/) | [启动指南](docs/16.%20ECU%20Gateway%20启动与联调指南.md)、[日常联调](docs/17.%20WSL%20挂载%20USB%20串口设备操作手册.md)、[Qt 源码阅读顺序](docs/18.%20Qt上位机软件架构说明.md)、[通信机制](docs/19.%20Qt上位机与Gateway通信机制说明.md) |

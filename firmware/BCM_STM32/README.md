# STM32 BCM 固件

BCM 是系统的车身控制节点。当前固件通过 USART1 向 Gateway 发送心跳，接收外部客户端逻辑地址发来的灯光请求，用三个低电平点亮的 LED 模拟车灯，并返回执行结果。

## 硬件与开发环境

| 项目 | 配置 |
| --- | --- |
| 芯片与时钟 | 野火 STM32F103 指南者，STM32F103VET6，Cortex-M3，系统时钟 72 MHz |
| 工具链 | Keil MDK、Arm Compiler 6.24、Keil STM32F1xx DFP 2.4.1。CubeMX 6.19.0，STM32Cube FW_F1 V1.8.7 |
| USART1 | PA9 TX、PA10 RX，115200 baud、8N1，无硬件流控 |
| 接收 DMA | DMA1 Channel 5，循环模式。USART1 和 DMA 通道均使能中断 |
| 调试烧录 | ST-Link、SWD，PA13 SWDIO、PA14 SWCLK |
| LED | 近光灯用 PB5 红灯，远光灯用 PB0 绿灯，示宽灯用 PB1 蓝灯。低电平点亮，上电初始化为关闭 |

## 工程目录

后续开发和版本管理以仓库内的 `firmware/BCM_STM32/` 为唯一维护目录。桌面工程仅作备份。

| 路径 | 内容 |
| --- | --- |
| [Core/Src/main.c](Core/Src/main.c) | 初始化外设、启动接收，循环取字节、检查超时并调用心跳任务 |
| [uart_rx.c](Core/Src/uart_rx.c) | 处理循环 DMA 的 IDLE、HT、TC 事件，提取新增字节并管理 FIFO |
| [uart_protocol.c](Core/Src/uart_protocol.c) | 状态机解帧、超时和 CRC 校验、请求解码、响应与心跳封装 |
| [bcm_app.c](Core/Src/bcm_app.c) | 控制 LED，处理错误码，发送响应，管理心跳周期和序列号 |
| [Core/Src](Core/Src/) 和 [Core/Inc](Core/Inc/) | USART、DMA、GPIO、时钟和中断配置及头文件 |
| [Drivers](Drivers/) | STM32F1 HAL 和 CMSIS，含各自的许可文件 |
| [MDK-ARM](MDK-ARM/) | Keil 工程、启动汇编和调试配置 |
| [bcm_firmware.ioc](bcm_firmware.ioc) | CubeMX 外设和引脚配置 |
| [docs](docs/) | 工程配置、接收机制和调试笔记 |

## 接收与业务处理

1. 初始化后调用 `HAL_UARTEx_ReceiveToIdle_DMA`。IDLE、DMA 半传输或传输完成事件触发回调。回调根据上一次和当前 DMA 位置，将新增字节从 256 字节 DMA 缓冲区写入软件 FIFO，支持绕回。FIFO 可用 2047 字节，写满时丢弃新到字节并计数。
2. `main` 从 FIFO 逐字节读取并调用 `UART_Parser_Feed`。解析器寻找 `AA 55`，读取大端 `LEN`，按 `LEN + 6` 收齐候选。当前接收长度范围为 7～1024，最长候选 1030 字节。CRC-16/MODBUS 覆盖两字节 `LEN` 和业务段，CRC 高字节先发。坏长度、坏 CRC 或 200 ms 空闲使候选复位。
3. CRC 正确且请求符合以下条件时，解析器同步调用 `BCM_HandleControlRequest` 执行控制。仅接受 `SRC=05`、`DST=02`、`TYPE=02`、`LEN=10` 且 `SEQ` 非零的 CONTROL_REQ。Payload 是命令、灯型和状态各一字节。命令 `01` 为 SET_LIGHT，灯型 `01/02/03` 依次为近光、远光、示宽，状态 `00/01` 为关和开。
4. 执行后用 `HAL_UART_Transmit` 阻塞发送 17 字节 CONTROL_RESP，交换源和目标并复用原序号。返回码为 0（成功）、1001（参数错误）、1002（不支持的命令）或 1003（不支持的灯型），反馈文本为空。主循环每 1000 ms 也尝试阻塞发送一条 BCM → Gateway 的空 Payload 心跳，发送成功后递增序号并跳过 0。

帧字段与 [Gateway UART 字段速查表](../../docs/10.%20UART二进制字段速查表.md) 对应。Linux Gateway 解码 BCM 报文，并用合法心跳更新 BCM 在线状态。Gateway 可将外部客户端控制请求经 UART 转发给 BCM，并将执行响应回送到客户端。

## 编译、烧录和联调

1. 在 Windows 的 Keil MDK 安装上述 Arm Compiler 和 STM32F1 设备包，打开 [MDK-ARM/bcm_firmware.uvprojx](MDK-ARM/bcm_firmware.uvprojx)，选择 `bcm_firmware`，执行 **Rebuild**。工程配置将产物写入 `MDK-ARM/bcm_firmware/`。
2. 将 ST-Link 接到板卡的 SWD，确认 SWDIO、SWCLK、GND 和目标电压参考，选择 STM32F103VE 对应的 Flash 算法，再执行 **Download**。
3. 用匹配板卡电平的 USB 转串口连接，TX 与 RX 交叉、共地。终端设为 115200、8N1，以十六进制发送下方完整字节序列，用于打开近光模拟红灯。
4. 观察 PB5 红灯、同序号控制响应和周期心跳。要从 Linux 查看心跳，可关闭占用串口的终端，再用 `GATEWAY_UART_DEVICE` 启动 Gateway。

```text
请求                 AA 55 00 0A 05 02 02 00 00 00 2A 01 01 01 FB 54
成功响应预期         AA 55 00 0B 02 05 03 00 00 00 2A 00 00 00 00 AE F0
SEQ=1 的心跳参考     AA 55 00 07 02 04 04 00 00 00 01 52 59
```

## 单板验收与系统进度

模块化重构完成后，项目开发者在实体板卡上手动回归，确认三色 LED 开关、正常及错误 CRC 处理、200 ms 接收超时、CONTROL_RESP 响应和周期心跳均正常。

跨链路控制已通过 PTY 自动化验证，Qt 与实体 BCM 的完整系统联调待验收。

## 第三方组件

STM32F1 HAL 和 CMSIS 随工程保留版权及许可文件。HAL 的完整 BSD-3-Clause 条款见 [HAL LICENSE.md](Drivers/STM32F1xx_HAL_Driver/LICENSE.md)，CMSIS 的 Apache-2.0 条款见 [CMSIS LICENSE.txt](Drivers/CMSIS/LICENSE.txt)。Keil 设备包由开发环境安装，设备包生成的调试模板由本机 Keil 管理。

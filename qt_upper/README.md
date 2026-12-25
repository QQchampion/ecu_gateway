# ECU Gateway 监控与模拟

三个 Qt 程序独立启动。界面优先使用 Noto Sans CJK SC，WSL 缺少中文字体时加载 Windows 的微软雅黑。需要 Qt 6.4+ Widgets、Network、C++17、Ninja 和 nlohmann_json。两个模拟窗口直接编译仓库原有 TCP 帧与业务 JSON 编解码源码，构建输出放在 qt_upper/build。

## 启动三个窗口

先从仓库根目录构建。以下命令假设现有 Gateway 已构建在 build/gateway。

```bash
cmake -S qt_upper -B qt_upper/build -G Ninja
cmake --build qt_upper/build -j4
```

确认没有运行另一份 Gateway，在单独终端启动原程序并保存行缓冲日志。

```bash
GATEWAY_UART_DEVICE=/dev/ttyUSB0 stdbuf -oL -eL ./build/gateway 2>&1 | tee /tmp/ecu-gateway.log
```

在另一个终端执行：

```bash
./qt_upper/build/ecu_monitor /tmp/ecu-gateway.log &
./qt_upper/build/cluster_gui &
./qt_upper/build/power_gui &
```

先退出同 ID 的命令行 ECU，再分别点击 Cluster 和 Power 的连接按钮。每种图形客户端有进程锁，命令行客户端由 Gateway 执行身份互斥。TCP 已连接仅表示传输层建立，注册结果看 Gateway 日志。Power 点击立即上报或勾选自动上报，Cluster 双表盘显示最近收到的数据，超过 3 秒灰显。发送日志中的已入队表示本机 socket 接受写入。

每次建连先发注册心跳，暂停只作用于后续周期心跳。自动上报与心跳可独立开关。意外断开约 2.5 秒后重试，手动断开取消重试。切换设备时先断开旧客户端。

## 测试和截图

先退出正在运行的 Gateway 和监控台，保证本机 5000 端口空闲。配置时检测到 `build/gateway` 才会注册 PTY 联测，也可用 `-DGATEWAY_BIN=/绝对路径/gateway` 指定。测试启动原 Gateway，在 Qt 离屏环境中创建三个真实窗口，验证手动和自动上报、原始数据、超时恢复和断线重连。生成的截图放在指定目录。

```bash
ctest --test-dir qt_upper/build --output-on-failure
QT_QPA_PLATFORM=offscreen qt_upper/build/link_test build/gateway qt_upper/build/link-shots
```

[监控台](screenshots/monitor/devices.png) · [动力端](screenshots/power.png) · [仪表端](screenshots/cluster.png)

## Gateway 监控台

监控台默认跟读 `/tmp/ecu-gateway.log`。自定义路径可以作为第一个参数传入，也可以点击“打开日志”。请让 `tee` 和监控台使用同一个文件。切换文件、文件重建或重连时从末尾开始读取，避免回放历史状态。串口由 Gateway 独占，启动前退出 `od` 等串口读程序。

- 监控台自动连接 `127.0.0.1:5000`，以 External Client（05）发送注册心跳，每秒续发。请只运行一个 05 客户端。异常断开约 2 秒后重试，手动暂停后需点击“连接 Gateway 控制”。
- Gateway 没有对外的设备快照查询或注册回执。监控台从新日志确认 05 登记，按注册、断开和状态变更更新设备。中途接入时，未知设备可由 3 秒内的两次心跳确认。已降级或离线的设备等待网关明确恢复。日志停更、严重积压或连接中断时，在线状态失效。未出现新记录的设备可能保持未知。
- 设备控制页在 05 登记且 BCM 在线时开放。近光、远光、示宽分别对应红、绿、蓝 LED。一次只允许一个请求，只有对应序号的 BCM 成功响应才更新灯态。Gateway 超时约 2 秒，监控台等待上限为 4 秒。灯态表示最近的确认结果，协议不提供灯态回读。
- 通信监控最多保留 2000 条记录。点击一行查看完整内容，清空显示不改变设备状态。协议调试仅生成 JSON 预览。
- 窄窗口用左上角下拉框切换页面。使用 Ctrl 与加号、减号或滚轮调整 75%～150% 缩放，Ctrl+0 恢复 100%。

## 联测截图

下图来自 Qt 离屏环境、真实 Gateway 和 PTY 模拟的 BCM。测试主动注入灯型错误和超时。截图不代表实体硬件验收。

[设备监控](screenshots/monitor/devices.png) · [通信拓扑](screenshots/monitor/network.png) · [通信监控](screenshots/monitor/traffic.png) · [协议调试](screenshots/monitor/protocol.png) · [设备控制](screenshots/monitor/control.png)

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
stdbuf -oL -eL ./build/gateway 2>&1 | tee qt_upper/gateway.log
```

在另一个终端执行：

```bash
./qt_upper/build/ecu_monitor qt_upper/gateway.log &
./qt_upper/build/cluster_gui &
./qt_upper/build/power_gui &
```

先退出同 ID 的命令行 ECU，再分别点击 Cluster 和 Power 的连接按钮。每种图形客户端有进程锁，命令行客户端由 Gateway 执行身份互斥。TCP 已连接仅表示传输层建立，注册结果看 Gateway 日志。Power 点击立即上报或勾选自动上报，Cluster 双表盘显示最近收到的数据，超过 3 秒灰显。发送日志中的已入队表示本机 socket 接受写入。

每次建连先发注册心跳，暂停只作用于后续周期心跳。自动上报与心跳可独立开关。意外断开约 2.5 秒后重试，手动断开取消重试。切换设备时先断开旧客户端。

## 测试和截图

在端口 5000 空闲时运行联调。测试启动原 Gateway，在 Qt 离屏环境中创建三个真实窗口，验证手动和自动上报、原始数据、超时恢复和断线重连。生成的截图放在指定目录。

```bash
ctest --test-dir qt_upper/build --output-on-failure
QT_QPA_PLATFORM=offscreen qt_upper/build/link_test build/gateway qt_upper/screenshots
```

[监控台](screenshots/gateway.png) · [动力端](screenshots/power.png) · [仪表端](screenshots/cluster.png)

## 监控台使用说明

桌面程序使用 Qt 6 Widgets 和 C++17。左侧切换设备、通信、协议调试和 BCM 控制。启动后进入标明来源的演示模式，可以直接体验四个页面。

## 查看真实记录

点击 **打开 Gateway 日志** 选择普通文本文件，或在启动命令后传入文件路径。程序先读取已有内容，再跟读追加的完整行。若你准备启动原来的 Gateway，可以在它自己的终端将输出同时保存到文件：

```bash
stdbuf -oL -eL ./build/gateway 2>&1 | tee -a qt_upper/gateway.log
```

日志模式跟读已捕获的 Gateway 输出。进入设备控制页并点击 **连接 Gateway 控制** 后，监控台通过本机 TCP 5000 以 External Client（ID 05）登记。Gateway 管理串口，监控台分别显示设备状态和控制请求、响应记录。日志视图最多保留 2000 行。

| 页面 | 可以做什么 |
|---|---|
| 设备监控 | 查看 Gateway 启动监听、TCP 注册、断连、降级与恢复，以及 BCM UART 心跳和在线状态。状态是最后观测值，静默退出无法从旧文件判断。时间显示本机读取时间，回放历史日志时也使用读取时间。 |
| 通信监控 | 按任一端设备、消息类型、通道组合筛选，点击行看原始字段。路由目标、解码成功、写入失败分别展示；原日志缺失的 seq、Payload 和发送结果不补造。清空只清理本地显示。 |
| 协议调试 | 表单生成 Power → Cluster 的 STATUS 或 External Client → BCM 的 SET_LIGHT JSON 预览，不发送。 |
| 设备控制 | 演示模式提供本地模拟回执。真实模式提供三个灯各自的开关按钮，只有匹配到 BCM 成功响应才确认该灯状态。失败时显示响应来源、错误码和原因。 |

监控台通过日志跟读显示 DeviceManager 的状态变化。灯控走现有业务 TCP 接口，单次只允许一个请求在途，Gateway 等待响应 2 秒。网关产生的失败使用错误码 1004，并提供不可用、忙、发送失败、断开或超时原因。超时后的实体灯状态需要重新确认。

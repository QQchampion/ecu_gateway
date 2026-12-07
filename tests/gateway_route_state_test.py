import json
import os
import select
import socket
import struct
import subprocess # 启动 Gateway 程序
import sys
import time

# 构造并发送消息
def send(sock, src, dst, kind, seq):
    payload = {"speed_kmh": 60.0, "rpm": 2000, "coolant_temp_c": 85.0,
               "engine_status": "RUNNING"} if kind == 1 else {}
    # json序列化、encode():将字符串转为字节数据
    body = json.dumps({"src_id": src, "dst_id": dst, "msg_type": kind,
                       "seq": seq, "payload": payload}).encode()
    sock.sendall(struct.pack("!I", len(body)) + body) # !I 按照网络字节序（大端序）

# Python 启动一个外部程序 C++ Gateway
gateway = subprocess.Popen([sys.argv[1]],  # Gateway 可执行文件的路径
                            stdout=subprocess.PIPE, # 接收 Gateway 的标准输出
                            stderr=subprocess.PIPE) # 接收 Gateway 的错误输出
sockets = []
log = ""

# 指定时间内收集 Gateway 的日志
def collect(seconds):
    global log
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        ready, _, _ = select.select([gateway.stdout, gateway.stderr], [], [],
                                    min(0.1, until - time.monotonic()))
        for pipe in ready:
            log += os.read(pipe.fileno(), 4096).decode()

# 等待某段指定日志出现
def expect(text, seconds=1): # (期望日志找到的内容，最多等待多少秒)
    until = time.monotonic() + seconds # 计算截止时间
    while text not in log and time.monotonic() < until: # 没找到且未超时
        collect(0.1) # 收集接下来 0.1 秒内产生的日志

    # 断言：让程序自动检查某个条件是否成立，如果不成立，就报错，告诉你程序没有达到预期结果
        # 若成立，程序通过，继续执行；
        # 若不成立，抛出 AssertionError，测试失败
    assert text in log, f"missing {text!r}: {log!r}"

# TCP 通信测试函数
def connect():
    sock = socket.create_connection(("127.0.0.1", 5000), timeout=2)
    sock.settimeout(0.35)
    sockets.append(sock)
    return sock

# 检查消息中的 seq 序号是否符合预期
def forwarded(sock, seq):
    size = struct.unpack("!I", sock.recv(4))[0] # 获取报文长度
    data = b""
    while len(data) < size:
        data += sock.recv(size - len(data))
    assert json.loads(data)["seq"] == seq

# 验证目标设备没有收到 STATUS
def rejected(sock):
    try:
        # sock.recv(1):只关心是否接收到而具体内容，故只收1个字节，
        assert not sock.recv(1), "STATUS was forwarded"
    except socket.timeout:
        pass


try:

    # === 第一阶段：设备连接与登记 === 
    # 等待 Gateway 启动成功
    expect("Gateway listening")
    # Power、Cluster 创建两个 TCP 连接
    power, cluster = connect(), connect()
    # 按协议发送心跳消息
    # （1：Power ECU；3：Cluster ECU；4：Gateway；kind=4：心跳/登记消息；seq：消息序号）
    send(power, 1, 4, 4, 1)
    send(cluster, 3, 4, 4, 1)
    # 验证两个设备是否成功登记
    expect("Registered: Power ECU")
    expect("Registered: Cluster ECU")
    # Power 向 Cluster 发送 STATUS
    send(power, 1, 3, 1, 2)
    # 检查 Cluster 是否真的收到了序号为 2 的消息
    forwarded(cluster, 2)

    # === 第二阶段：测试未登记设备 === 
    # 创建一个新的 TCP 连接
    unknown = connect()
    # 故意冒充 Power ECU
    send(unknown, 1, 3, 1, 3)
    # 验证 Cluster 没有收到这条消息
    rejected(cluster)

    # === 第三阶段：Power 进入 DEGRADED === 
    # 等待最多 4 秒，观察 Power ECU 是否从 ONLINE 变成 DEGRADED
    expect("State: Power ECU ONLINE -> DEGRADED", 4)
    # Cluster 发送心跳
    send(cluster, 3, 4, 4, 2)  # 在发送方 Power ECU 处于 DEGRADED 时，保持接收方 Cluster ECU 处于 ONLINE。
    expect("Heartbeat: Cluster ECU")
    
    send(power, 1, 3, 1, 4)
    forwarded(cluster, 4)

    send(power, 1, 4, 4, 5)
    send(power, 1, 4, 4, 6)
    expect("State: Power ECU DEGRADED -> ONLINE")
    expect("State: Cluster ECU ONLINE -> DEGRADED", 4)
    send(power, 1, 3, 1, 7)
    forwarded(cluster, 7)

    # === 第四阶段：Cluster 进入 OFFLINE ===     
    expect("State: Cluster ECU DEGRADED -> OFFLINE", 7)
    send(power, 1, 4, 4, 8)
    send(power, 1, 4, 4, 81)
    expect("State: Power ECU DEGRADED -> ONLINE")
    send(power, 1, 3, 1, 9)
    rejected(cluster)
    expect("route target unavailable: Cluster ECU")
    send(cluster, 3, 4, 4, 10)
    send(cluster, 3, 4, 4, 11)
    expect("State: Cluster ECU OFFLINE -> ONLINE")
    send(power, 1, 3, 1, 12)
    forwarded(cluster, 12)

    # === 第五阶段：Power 进入 OFFLINE === 
    # Cluster 循环发送心跳
    for seq in range(20, 28):
        time.sleep(0.85)
        send(cluster, 3, 4, 4, seq)
    # POWER由于没有心跳而掉线
    expect("State: Power ECU DEGRADED -> OFFLINE")
    send(power, 1, 3, 1, 13) # 上报状态
    rejected(cluster)
    expect("route sender unavailable: Power ECU")

    # 第一次心跳：
    send(power, 1, 4, 4, 14) # power向网关发送心跳
    send(power, 1, 3, 1, 141) # power向网关发送状态上报
    rejected(cluster)

    # 第二次心跳：
    send(power, 1, 4, 4, 15)
    expect("State: Power ECU OFFLINE -> ONLINE")
    send(power, 1, 3, 1, 16)
    forwarded(cluster, 16)
    print("PASS: state based STATUS admission and heartbeat recovery")


finally:
    for sock in sockets:
        sock.close()
    gateway.terminate()
    try:
        out, err = gateway.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        gateway.kill()
        out, err = gateway.communicate()
    print(log + out.decode(), end="")
    print(err.decode(), end="", file=sys.stderr)

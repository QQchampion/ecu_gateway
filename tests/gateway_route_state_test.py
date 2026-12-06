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
def expect(text, seconds=1):
    until = time.monotonic() + seconds
    while text not in log and time.monotonic() < until:
        collect(0.1)
    assert text in log, f"missing {text!r}: {log!r}"

# TCP 通信测试函数
def connect():
    sock = socket.create_connection(("127.0.0.1", 5000), timeout=2)
    sock.settimeout(0.35)
    sockets.append(sock)
    return sock

# 目标 ECU 是否真的收到了 Gateway 转发的 STATUS
def forwarded(sock, seq):
    size = struct.unpack("!I", sock.recv(4))[0]
    data = b""
    while len(data) < size:
        data += sock.recv(size - len(data))
    assert json.loads(data)["seq"] == seq

# 验证目标设备没有收到 STATUS
def rejected(sock):
    try:
        assert not sock.recv(1), "STATUS was forwarded"
    except socket.timeout:
        pass


try:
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

    # A socket without registration has no device state and cannot route STATUS.
    # 创建一个新的 TCP 连接
    unknown = connect()
    # 故意冒充 Power ECU
    send(unknown, 1, 3, 1, 3)
    # 验证 Cluster 没有收到这条消息
    rejected(cluster)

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

    for seq in range(20, 28):
        time.sleep(0.85)
        send(cluster, 3, 4, 4, seq)
    expect("State: Power ECU DEGRADED -> OFFLINE")
    send(power, 1, 3, 1, 13)
    rejected(cluster)
    expect("route sender unavailable: Power ECU")
    send(power, 1, 4, 4, 14)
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

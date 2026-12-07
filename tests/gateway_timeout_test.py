import json
import os
import select
import socket
import struct
import subprocess
import sys
import time


def heartbeat(sock, src, seq):
    body = json.dumps({"src_id": src, "dst_id": 4, "msg_type": 4,
                       "seq": seq, "payload": {}}).encode()
    sock.sendall(struct.pack("!I", len(body)) + body)

# 模拟设备发送状态消息的测试函数
def status(sock, seq):
    body = json.dumps({"src_id": 1, "dst_id": 3, "msg_type": 1, "seq": seq,
                       "payload": {"speed_kmh": 60.0, "rpm": 2000,
                                   "coolant_temp_c": 85.0,
                                   "engine_status": "RUNNING"}}).encode()
    sock.sendall(struct.pack("!I", len(body)) + body)

# 检查消息中的 seq 序号是否符合预期
def forwarded(sock, seq):
    size = struct.unpack("!I", sock.recv(4))[0]
    body = b""
    while len(body) < size:
        body += sock.recv(size - len(body))
    assert json.loads(body)["seq"] == seq

# Python 启动一个外部程序 C++ Gateway
gateway = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
sockets = []
log = ""

# 指定时间内收集 Gateway 的日志
def collect(timeout=0):
    global log
    deadline = time.monotonic() + timeout
    while True:
        ready, _, _ = select.select([gateway.stdout, gateway.stderr], [], [],
                                    max(0, deadline - time.monotonic()))
        for pipe in ready:
            log += os.read(pipe.fileno(), 4096).decode()
        if not ready or time.monotonic() >= deadline:
            return


def expect(fragment, timeout=1.5):
    deadline = time.monotonic() + timeout
    while fragment not in log and time.monotonic() < deadline:
        collect(0.1)
    assert fragment in log, f"missing {fragment!r}: {log!r}"


def expect_count(fragment, count, timeout=1.5):
    deadline = time.monotonic() + timeout
    while log.count(fragment) < count and time.monotonic() < deadline:
        collect(0.1)
    assert log.count(fragment) >= count, f"missing {count} occurrences of {fragment!r}: {log!r}"


def connect():
    sock = socket.create_connection(("127.0.0.1", 5000), timeout=2)
    sock.settimeout(0.3)
    sockets.append(sock)
    return sock


try:
    # === 第一阶段：启动 Gateway，连接两个 ECU ===     
    # 等待 Gateway 启动
    expect("Gateway listening")
    power = connect()
    heartbeat(power, 1, 1)
    expect("Registered: Power ECU")
    # 开始计时时间
    start = time.monotonic()

    cluster = connect()
    heartbeat(cluster, 3, 1)
    expect("Registered: Cluster ECU")

    # === 第二部分：验证两个设备的超时计时相互独立 === 
    # 让 Power 定期发送心跳
    for seq in range(2, 5):
        time.sleep(0.8)
        heartbeat(power, 1, seq)
        expect_count("Heartbeat: Power ECU", seq - 1)
    collect(0.1)
    # 检查 Power 有没有进入 DEGRADED
    assert "State: Power ECU ONLINE -> DEGRADED" not in log
    expect("State: Cluster ECU ONLINE -> DEGRADED")
    expect("State: Power ECU ONLINE -> DEGRADED", 3.0)
    expect("State: Cluster ECU DEGRADED -> OFFLINE", 3.5)
    # 检查 Power 是否过早进入 OFFLINE
    assert "State: Power ECU DEGRADED -> OFFLINE" not in log, "timers were not independent"
    expect("State: Power ECU DEGRADED -> OFFLINE", 3.5)
    # 检查整个超时测试是否在 10 秒内完成
    assert time.monotonic() - start < 10, "timeout test took unexpectedly long"
    # 检查 Gateway 进程是否还在运行，返回 None，表示进程尚未退出
    assert gateway.poll() is None
    heartbeat(cluster, 3, 2)
    expect("Heartbeat: Cluster ECU")
    heartbeat(cluster, 3, 3)
    expect("State: Cluster ECU OFFLINE -> ONLINE")
    heartbeat(power, 1, 5)
    heartbeat(power, 1, 6)
    expect("State: Power ECU OFFLINE -> ONLINE")

    # === 第三部分：停止 Power 心跳 === 
    stopped_at = time.monotonic() # 记录停止 Power 心跳的起始时间
    seq = 100
    forwarded_while_degraded = False # 记录 DEGRADED 阶段是否成功转发过 STATUS
    while time.monotonic() - stopped_at < 6.7:
        heartbeat(cluster, 3, seq)
        status(power, seq)
        # === 第四部分：检查 STATUS 是否成功转发 === 
        elapsed = time.monotonic() - stopped_at
        if elapsed < 4.5:
            forwarded(cluster, seq) # 从 Cluster 的 TCP 连接读取 Gateway 转发的消息，并检查消息序号是否正确
            if "State: Power ECU ONLINE -> DEGRADED" in log:
                forwarded_while_degraded = True
        else:
            try:
                forwarded(cluster, seq)
            except socket.timeout:
                pass  # Expected once Power has become OFFLINE.
        collect(0.01)
        time.sleep(0.65)
        seq += 1

    expect("State: Power ECU ONLINE -> DEGRADED")
    assert forwarded_while_degraded, "no STATUS received after Power became DEGRADED"
    expect("State: Power ECU DEGRADED -> OFFLINE")
    assert gateway.poll() is None
    assert "Disconnected: Power ECU" not in log
    heartbeat(cluster, 3, seq)
    status(power, seq)
    try:
        forwarded(cluster, seq)
        raise AssertionError("OFFLINE Power STATUS was forwarded")
    except socket.timeout:
        pass
    expect("route sender unavailable: Power ECU")
    power.close()
    expect("Disconnected: Power ECU")
    assert log.count("State: Cluster ECU ONLINE -> DEGRADED") == 1
    print("PASS: timeouts, STATUS does not refresh heartbeat, OFFLINE route rejection, TCP disconnect")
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

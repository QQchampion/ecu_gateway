import json
import os
import select
import socket
import struct
import subprocess
import sys
import time


def receive(sock):
    def exact(size):
        data = b""
        while len(data) < size:
            chunk = sock.recv(size - len(data))
            assert chunk, "socket closed before frame completed"
            data += chunk
        return data
    size = struct.unpack("!I", exact(4))[0]
    return json.loads(exact(size))


def heartbeat(sock, seq):
    body = json.dumps({"src_id": 3, "dst_id": 4, "msg_type": 4,
                       "seq": seq, "payload": {}}).encode()
    sock.sendall(struct.pack("!I", len(body)) + body)

# === 测试1：检查 Power ECU 发出的消息 ===
# 不改变 Gateway 固定端口的情况下，检查 Power ECU 在线路上实际发送的协议数据.
# 创建一个 TCP Socket
listener = socket.socket()
listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
listener.bind(("127.0.0.1", 5000))

# 开始监听
listener.listen(1)

# 启动 Power ECU，并接收它发送的消息
power = subprocess.Popen([sys.argv[2]], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
try:
    listener.settimeout(2) # 设置等待超时时间为 2 秒
    peer, _ = listener.accept() # 等待 Power ECU 连接
    with peer:
        peer.settimeout(2)
        messages = [receive(peer) for _ in range(6)]
        # 检查六条消息的类型是不是心跳/状态，交替进行
        assert [m["msg_type"] for m in messages] == [4, 1, 4, 1, 4, 1]
        # 序列号是不是1-7
        assert [m["seq"] for m in messages] == list(range(1, 7))
finally:
    power.terminate() # 终止 Power ECU 进程
    power.communicate(timeout=2) # 等待进程结束，并收集剩余输出
    listener.close() # 关闭 Python 的监听 Socket

# === 测试2：真实 Gateway 集成测试 === 
# 启动 Gateway
gateway = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
power = None
cluster = None
log = ""
try:
    # 等待 Gateway 启动成功，最多等待 2 秒
    deadline = time.monotonic() + 2 # 获取单调时钟
    while "Gateway listening" not in log and time.monotonic() < deadline:
        # 等待 Gateway 的输出管道是否有数据
        ready, _, _ = select.select([gateway.stdout], [], [], 0.1)
        if ready:
            log += os.read(gateway.stdout.fileno(), 4096).decode()

    # 检查 Gateway 是否成功启动
    assert "Gateway listening" in log
    # 模拟 Cluster ECU
    cluster = socket.create_connection(("127.0.0.1", 5000), timeout=2)
    cluster.settimeout(2)
    # 模拟 Cluster ECU 发送第一条 HEARTBEAT
    heartbeat(cluster, 1)
    # Cluster ECU 已经接入，并完成设备身份登记
    power = subprocess.Popen([sys.argv[2]], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    end = time.monotonic() + 7
    count = 0
    seq = 2
    while time.monotonic() < end:
        message = receive(cluster)

        # msg_type == 1：收到的是 STATUS 
        # src_id == 1：消息来源是 Power ECU
        assert message["msg_type"] == 1 and message["src_id"] == 1
        count += 1
        heartbeat(cluster, seq)
        seq += 1
    # 成功接收七条 STATUS 并且 Power ECU 子进程仍然运行
    assert count >= 7 and power.poll() is None
    ready, _, _ = select.select([gateway.stdout], [], [], 0.1)
    if ready:
        log += os.read(gateway.stdout.fileno(), 4096).decode()
    assert "State: Power ECU ONLINE -> DEGRADED" not in log
    assert "State: Power ECU DEGRADED -> OFFLINE" not in log
    # Power ECU 即使持续运行超过 6 秒，也不能因为没有心跳而被 Gateway 判定为离线。
    print("PASS: heartbeat before STATUS, shared seq, Power ECU stays ONLINE beyond 6s")
finally:
    if cluster:
        cluster.close()
    if power:
        power.terminate()
        power.communicate(timeout=2)
    gateway.terminate()
    gateway.communicate(timeout=2)

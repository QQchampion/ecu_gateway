import json
import os
import select
import socket
import struct
import subprocess
import sys
import time


# 按 Gateway 协议构造 JSON 消息，并加上 4 字节长度前缀发送
def send_message(sock, src, dst, kind, seq=1, payload=None):
    body = json.dumps({"src_id": src, "dst_id": dst, "msg_type": kind,
                       "seq": seq, "payload": {} if payload is None else payload}).encode()
    sock.sendall(struct.pack("!I", len(body)) + body)


def connect():
    sock = socket.create_connection(("127.0.0.1", 5000), timeout=2)
    sock.settimeout(0.3)
    return sock


def closed(sock):
    try:
        return sock.recv(1) == b""
    except ConnectionResetError:
        return True
    except socket.timeout:
        return False


# 发送 Power ECU 到 Cluster ECU 的合法 STATUS；seq 用于区分断连前后的消息
def status(sock, src=1, seq=2):
    send_message(sock, src, 3, 1, seq, {"speed_kmh": 60.0, "rpm": 2000,
                                     "coolant_temp_c": 85.0, "engine_status": "RUNNING"})


# 从 Cluster 的 TCP 连接读取完整帧，确认实际收到指定 seq 的 STATUS
def forwarded(sock, seq):
    size = struct.unpack("!I", sock.recv(4))[0]
    body = b""
    while len(body) < size:
        body += sock.recv(size - len(body))
    assert json.loads(body)["seq"] == seq


gateway = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True)
sockets = []
log = ""


def expect_log(message, count=1):
    global log
    deadline = time.monotonic() + 2
    while log.count(message) < count and time.monotonic() < deadline:
        ready, _, _ = select.select([gateway.stdout], [], [], 0.1)
        if ready:
            log += os.read(gateway.stdout.fileno(), 4096).decode()
    assert log.count(message) >= count, f"Gateway did not log {message!r} {count} times; got {log!r}"


try:
    # 等待 Gateway 开始监听，避免客户端连接早于服务启动
    for _ in range(50):
        try:
            probe = connect()
            probe.close()
            break
        except OSError:
            time.sleep(0.02)
    else:
        raise AssertionError("Gateway did not start")

    # === 第一阶段：Power 和 Cluster 登记，建立正常路由基线 ===
    power = connect(); sockets.append(power)
    send_message(power, 1, 4, 4)
    expect_log("Registered: Power ECU")
    send_message(power, 1, 4, 4, 2)
    expect_log("Heartbeat: Power ECU")
    assert log.count("Registered: Power ECU") == 1, "repeat heartbeat logged as registration"
    status(power)

    cluster = connect(); sockets.append(cluster)
    send_message(cluster, 3, 4, 4)
    expect_log("Registered: Cluster ECU")
    # 断连前的 STATUS 必须由 Cluster 实际收到
    status(power, seq=20)
    forwarded(cluster, 20)

    # === 第二阶段：拒绝重复登记、未登记业务消息和冒用身份 ===
    duplicate = connect(); sockets.append(duplicate)
    send_message(duplicate, 1, 4, 4)
    assert closed(duplicate), "duplicate identity accepted"
    assert log.count("Heartbeat: Power ECU") == 1, "duplicate identity updated heartbeat"

    unregistered = connect(); sockets.append(unregistered)
    status(unregistered)
    assert closed(unregistered), "unregistered STATUS accepted"

    forged = connect(); sockets.append(forged)
    send_message(forged, 5, 4, 4)
    expect_log("Registered: External Client")
    send_message(forged, 3, 4, 4)
    assert closed(forged), "forged src_id accepted"
    assert log.count("Heartbeat: Power ECU") == 1, "forged identity updated heartbeat"
    assert not closed(power), "forged identity affected POWER_ECU"

    # 消费断连前最后一条 STATUS，避免旧帧干扰重连后的 seq 验证
    status(power, seq=22)
    forwarded(cluster, 22)
    assert not closed(power), "POWER_ECU disconnected after repeat heartbeat"
    assert not closed(cluster), "CLUSTER_ECU disconnected"
    # === 第三阶段：确认旧连接已清理，再用相同 Device ID 重新登记 ===
    power.close()
    expect_log("Disconnected: Power ECU")
    replacement = connect(); sockets.append(replacement)
    send_message(replacement, 1, 4, 4)
    expect_log("Registered: Power ECU", 2)
    # 新连接发送不同 seq 的 STATUS，验证 Cluster 实际收到且路由恢复
    status(replacement, seq=21)
    forwarded(cluster, 21)
    assert not closed(replacement), "re-registered POWER_ECU disconnected"
    print("PASS: registration, repeat heartbeat, duplicate, unregistered and forged source")
    # 提供 ECU 程序参数时，继续验证真实 Power/Cluster 客户端可重新接入
    if len(sys.argv) == 4:
        replacement.close()
        cluster.close()
        time.sleep(0.1)
        clients = [subprocess.Popen([path], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    text=True) for path in sys.argv[2:]]
        try:
            expect_log("Registered: Power ECU", 3)
            expect_log("Registered: Cluster ECU", 2)
            time.sleep(2.2)
            assert all(client.poll() is None for client in clients), "ECU client exited early"
            print("PASS: Power ECU and Cluster ECU remain connected")
        finally:
            for client in clients:
                client.terminate()
                try:
                    out, err = client.communicate(timeout=2)
                except subprocess.TimeoutExpired:
                    client.kill()
                    out, err = client.communicate()
                print(out, end="")
                print(err, end="", file=sys.stderr)
finally:
    for sock in sockets:
        sock.close()
    gateway.terminate()
    try:
        out, err = gateway.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        gateway.kill()
        out, err = gateway.communicate()
    print(out, end="")
    print(err, end="", file=sys.stderr)

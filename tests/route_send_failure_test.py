import json
import os
import select
import socket
import struct
import subprocess
import sys
import time

# 构造 TCP 通信报文
def frame(src, dst, kind, seq, payload):
    body = json.dumps({"src_id": src, "dst_id": dst, "msg_type": kind,
                       "seq": seq, "payload": payload}).encode()
    return struct.pack("!I", len(body)) + body

# 建立 TCP 连接
def connect():
    sock = socket.create_connection(("127.0.0.1", 5000), timeout=2)
    sock.settimeout(2)
    return sock

# 准确接收指定长度的数据
def exact(sock, size):
    result = b""
    while len(result) < size:
        chunk = sock.recv(size - len(result))
        assert chunk, "connection closed before complete frame"
        result += chunk
    return result

# 启动网关
gateway = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
sockets = []
logs = ""

# 等待网关输出指定日志
def expect_log(text, count=1):
    global logs
    deadline = time.monotonic() + 3
    while logs.count(text) < count and time.monotonic() < deadline:
        ready, _, _ = select.select([gateway.stdout, gateway.stderr], [], [], 0.1)
        for pipe in ready:
            logs += os.read(pipe.fileno(), 4096).decode()
        assert gateway.poll() is None, f"Gateway exited: {logs}"
    assert logs.count(text) >= count, f"missing {text!r}: {logs}"


try:
    expect_log("Gateway listening")
    power = connect(); sockets.append(power)
    cluster = connect(); sockets.append(cluster)
    power.sendall(frame(1, 4, 4, 1, {}))
    cluster.sendall(frame(3, 4, 4, 1, {}))
    expect_log("Registered: Power ECU")
    expect_log("Registered: Cluster ECU")

    payload = {"speed_kmh": 60.0, "rpm": 2000,
               "coolant_temp_c": 85.0, "engine_status": "RUNNING"}
    power.sendall(frame(1, 3, 1, 2, payload))
    expect_log("route target send failed: Cluster ECU")
    assert cluster.recv(1) == b"", "old Cluster socket remained open"

    power.sendall(frame(1, 3, 1, 3, payload))
    expect_log("route target unavailable: Cluster ECU")

    replacement = connect(); sockets.append(replacement)
    replacement.sendall(frame(3, 4, 4, 1, {}))
    expect_log("Registered: Cluster ECU", 2)
    power.sendall(frame(1, 3, 1, 4, payload))
    length = struct.unpack("!I", exact(replacement, 4))[0]
    assert json.loads(exact(replacement, length)) == {
        "src_id": 1, "dst_id": 3, "msg_type": 1, "seq": 4, "payload": payload}
    print("PASS: injected target failure, target cleanup, sender survival and re-registration")
finally:
    for sock in sockets:
        sock.close()
    gateway.terminate()
    try:
        out, err = gateway.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        gateway.kill()
        out, err = gateway.communicate()
    print(logs + out.decode() + err.decode(), end="")

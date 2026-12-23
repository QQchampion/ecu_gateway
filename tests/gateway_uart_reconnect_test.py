"""用固定软链接轮换 PTY，检查串口恢复、旧请求清理、描述符数量和 TCP 路由。"""

import json
import os
from pathlib import Path
import pty
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

from gateway_uart_pty_test import read_exact, response, send_control, uart_frame, uart_heartbeat, wait_for


# 等待本轮新日志（输入：日志、进程、标志、预期累计次数；输出：无返回值，超时或进程退出时失败）
def wait_count(log, gateway, marker, count):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline and gateway.poll() is None:
        log.seek(0)
        if log.read().count(marker) >= count:
            return
        time.sleep(0.02)
    log.seek(0)
    raise AssertionError(log.read())


# 发送心跳或动力状态（输入：连接、源设备、序号、可选状态；输出：无返回值，发送一帧）
def send_ecu(peer, src, seq, status=None):
    data = json.dumps({"src_id": src, "dst_id": 3 if status else 4,
                       "msg_type": 1 if status else 4, "seq": seq,
                       "payload": status or {}}).encode()
    peer.sendall(struct.pack(">I", len(data)) + data)


# 在同一进程和三条 TCP 连接上轮换串口（输入：进程、日志、设备路径；输出：无返回值，检查每轮状态）
def exercise(gateway, log, path):
    address = ("127.0.0.1", 5000)
    with socket.create_connection(address, 3) as power, socket.create_connection(address, 3) as cluster, \
            socket.create_connection(address, 3) as client:
        send_ecu(power, 1, 1)
        send_ecu(cluster, 3, 1)
        send_control(client, 4, 1, {})
        for name in (b"Power ECU", b"Cluster ECU", b"External Client"):
            wait_for(log, b"Registered: " + name, gateway)
        fds = Path(f"/proc/{gateway.pid}/fd")
        baseline = len(list(fds.iterdir()))
        # 初始路径缺失，跨过两次重试期限，重复错误应被合并。
        time.sleep(2.2)
        log.seek(0)
        assert log.read().count(b"UART open failed") == 1
        status = {"speed_kmh": 60, "rpm": 2000, "coolant_temp_c": 85, "engine_status": "RUNNING"}
        payload = {"command": "SET_LIGHT", "light": "LOW_BEAM", "state": "ON"}
        for cycle in range(1, 5):
            seq = cycle * 10
            send_ecu(power, 1, seq)
            send_ecu(cluster, 3, seq)
            send_control(client, 4, seq, {})
            send_ecu(power, 1, seq + 1, status)
            assert response(cluster)["seq"] == seq + 1

            master, slave = pty.openpty()
            try:
                path.symlink_to(os.ttyname(slave))
                wait_count(log, gateway, b"UART listening on", cycle)
                assert len(list(fds.iterdir())) == baseline + 1
                # 打开串口不代表 BCM 上线，也不能把上一轮控制帧发给新设备。
                send_control(client, 2, seq + 1, payload)
                assert response(client)["payload"]["message"] == "BCM_UNAVAILABLE"
                assert not select.select([master], [], [], 0.05)[0]
                os.write(master, uart_heartbeat(seq))
                wait_for(log, f"type=4 seq={seq}\n".encode(), gateway)
                send_control(client, 2, seq + 2, payload)
                frame = read_exact(master, 16)
                wire_seq = int.from_bytes(frame[7:11], "big")
                assert frame == uart_frame(5, 2, 2, wire_seq, bytes([1, 1, 1]))
                os.write(master, uart_frame(2, 5, 3, wire_seq, bytes(4)))
                reply = response(client)
                assert reply["seq"] == seq + 2 and reply["payload"]["result"] == "SUCCESS"
                send_control(client, 2, seq + 3, payload)
                read_exact(master, 16)
                # 断开前留下长度合法的半帧，验证重开时清空旧候选。
                os.write(master, bytes.fromhex("AA 55 04 00 02"))
                time.sleep(0.04)
            finally:
                path.unlink(missing_ok=True)
                os.close(master)
                os.close(slave)
            assert response(client)["payload"]["message"] == "BCM_UART_DISCONNECTED"
            wait_count(log, gateway, b"State: BCM ECU ONLINE -> OFFLINE", cycle)
            assert len(list(fds.iterdir())) == baseline
            assert gateway.poll() is None
        log.seek(0)
        assert log.read().count(b"UART listening on") == 4


# 启动独立网关并清理子进程（输入：命令行中的网关路径；输出：测试通过信息或断言失败）
def main():
    with tempfile.TemporaryDirectory() as directory, tempfile.TemporaryFile() as output:
        path = Path(directory) / "ttyBCM"
        gateway = subprocess.Popen([sys.argv[1]], stdout=output, stderr=subprocess.STDOUT,
                                   env={**os.environ, "GATEWAY_UART_DEVICE": str(path)})
        try:
            with open(f"/proc/self/fd/{output.fileno()}", "rb") as log:
                wait_for(log, b"Gateway listening", gateway)
                exercise(gateway, log, path)
        finally:
            gateway.terminate()
            gateway.wait(timeout=5)
    print("PASS: UART startup retry, four PTY sessions, control, fd cleanup and TCP routing")


if __name__ == "__main__":
    main()

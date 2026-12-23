"""使用 PTY 验证 BCM 心跳在线管理、解帧超时恢复及与 TCP 共存。"""

import json
import os
import pty
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time


# 等待日志标记（输入：日志文件、目标字节串、进程；输出：无，未收到时抛出异常）
def wait_for(log, marker, gateway):
    end = time.monotonic() + 4
    while time.monotonic() < end:
        if gateway.poll() is not None:
            break
        log.seek(0)
        if marker in log.read():
            return
        time.sleep(0.01)
    log.seek(0)
    raise AssertionError(f"Missing {marker!r}:\n{log.read().decode(errors='replace')}")


# 封装动力 ECU 的 TCP 心跳（输入：序列号；输出：JSON 正文字节）
def heartbeat(seq):
    return json.dumps(
        {"src_id": 1, "dst_id": 4, "msg_type": 4, "seq": seq, "payload": {}}
    ).encode()


# 构造串口心跳（输入：序列号、源和目标 ID；输出：带大端 CRC 的完整帧）
def uart_heartbeat(seq, src=2, dst=4):
    return uart_frame(src, dst, 4, seq, b"")


# 构造串口帧（输入：源、目标、类型、序号和载荷；输出：完整帧）
def uart_frame(src, dst, kind, seq, payload):
    body = struct.pack(">HBBBI", 7 + len(payload), src, dst, kind, seq) + payload
    crc = 0xFFFF
    for byte in body:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xA001 if crc & 1 else 0)
    return b"\xAA\x55" + body + struct.pack(">H", crc)


# 发送带长度前缀的 TCP 心跳（输入：套接字、序列号；输出：无返回值）
def send_tcp(peer, seq):
    body = heartbeat(seq)
    peer.sendall(struct.pack(">I", len(body)) + body)


# 运行 Gateway 串口集成测试（输入：命令行中的 Gateway 路径；输出：无，失败时抛出异常）
def main():
    master, slave = pty.openpty()
    try:
        with tempfile.TemporaryFile() as output:
            # 用独立的文件偏移读日志，避免影响进程写入。
            gateway = subprocess.Popen(
                [sys.argv[1]],
                env={**os.environ, "GATEWAY_UART_DEVICE": os.ttyname(slave)},
                stdout=output,
                stderr=subprocess.STDOUT,
            )
            try:
                with open(f"/proc/self/fd/{output.fileno()}", "rb") as log:
                    wait_for(log, b"UART listening on", gateway)
                    wait_for(log, b"Gateway listening", gateway)
                    with socket.create_connection(("127.0.0.1", 5000), timeout=2) as peer:
                        send_tcp(peer, 1)
                        wait_for(log, b"Registered: Power ECU", gateway)
                        frame = bytes.fromhex("AA 55 00 07 02 04 04 00 00 00 01 52 59")
                        os.write(master, frame)
                        wait_for(log, b"UART received: src=BCM ECU", gateway)

                        # 合法长度的半帧包含完整心跳，超时重扫应交付该心跳。
                        os.write(master, bytes.fromhex("AA 55 04 00") + frame)
                        wait_for(log, b"timeouts=1", gateway)
                        log.seek(0)
                        assert log.read().count(b"UART received: src=BCM ECU") == 2

                        wait_for(log, b"State: BCM ECU NONE -> ONLINE", gateway)

                        # 连续发送超过降级阈值，确认合法心跳持续刷新时间。
                        for seq in range(2, 7):
                            os.write(master, uart_heartbeat(seq))
                            time.sleep(0.8)
                        log.seek(0)
                        assert b"State: BCM ECU ONLINE -> DEGRADED" not in log.read()

                        # 每秒注入坏 CRC 和 CRC 正确但身份或方向非法的心跳。
                        # 若任意一类刷新状态，则这段时间内不会出现离线记录。
                        bad_crc = bytearray(uart_heartbeat(7))
                        bad_crc[-1] ^= 1
                        for seq in range(8, 15):
                            os.write(master, bad_crc + uart_heartbeat(seq, src=1) +
                                     uart_heartbeat(seq, dst=3))
                            time.sleep(1)
                        wait_for(log, b"crc=1", gateway)
                        wait_for(log, b"State: BCM ECU ONLINE -> DEGRADED", gateway)
                        wait_for(log, b"State: BCM ECU DEGRADED -> OFFLINE", gateway)

                        os.write(master, uart_heartbeat(15))
                        wait_for(log, b"type=4 seq=15", gateway)
                        log.seek(0)
                        assert b"State: BCM ECU OFFLINE -> ONLINE" not in log.read()
                        os.write(master, uart_heartbeat(16))
                        wait_for(log, b"State: BCM ECU OFFLINE -> ONLINE", gateway)

                        with socket.create_connection(("127.0.0.1", 5000), timeout=4) as control:
                            exercise_control(control, master, log, gateway)
                            payload = {"command": "SET_LIGHT", "light": "LOW_BEAM", "state": "OFF"}
                            send_control(control, 2, 46, payload)
                            read_exact(master, 16)
                            os.close(master)
                            master = -1
                            reply = response(control)
                            assert reply["seq"] == 46 and reply["payload"]["message"] == "BCM_UART_DISCONNECTED"
                            wait_for(log, b"UART disconnected", gateway)
                            wait_for(log, b"State: BCM ECU ONLINE -> OFFLINE", gateway)
                            send_control(control, 2, 47, payload)
                            reply = response(control)
                            assert reply["seq"] == 47 and reply["payload"]["message"] == "BCM_UNAVAILABLE"
                        send_tcp(peer, 2)
                        wait_for(log, b"Heartbeat: Power ECU", gateway)
            finally:
                gateway.terminate()
                gateway.wait(timeout=5)
    finally:
        if master >= 0:
            os.close(master)
        os.close(slave)
    print("PASS: Gateway UART heartbeat, shared timerfd, TCP coexistence and BCM control routing")


# 读取指定字节数（输入：TCP socket 或 PTY fd、字节数；输出：完整数据，超时或断开时失败）
def read_exact(peer, count):
    data = bytearray()
    while len(data) < count:
        assert select.select([peer], [], [], 4)[0], "等待控制帧超时"
        remaining = count - len(data)
        chunk = os.read(peer, remaining) if isinstance(peer, int) else peer.recv(remaining)
        assert chunk, "控制链路提前关闭"
        data.extend(chunk)
    return bytes(data)


# 发送 TCP 控制消息（输入：客户端、类型、序号和载荷；输出：无返回值）
def send_control(peer, kind, seq, payload):
    body = json.dumps({"src_id": 5, "dst_id": 4 if kind == 4 else 2,
                       "msg_type": kind, "seq": seq, "payload": payload}).encode()
    peer.sendall(struct.pack(">I", len(body)) + body)


# 读取 TCP 控制响应（输入：客户端；输出：响应 JSON 对象）
def response(peer):
    size = struct.unpack(">I", read_exact(peer, 4))[0]
    return json.loads(read_exact(peer, size))


# 验证真实网关的控制路由（输入：TCP 客户端、PTY、日志、网关进程；输出：无，断言失败即测试失败）
def exercise_control(peer, master, log, gateway):
    send_control(peer, 4, 1, {})
    wait_for(log, b"Registered: External Client", gateway)
    lights = ("LOW_BEAM", "HIGH_BEAM", "POSITION")
    last_uart_seq = 0
    for index, light in enumerate(lights, 1):
        for on in (True, False):
            seq = index * 10 + int(on)
            payload = {"command": "SET_LIGHT", "light": light, "state": "ON" if on else "OFF"}
            send_control(peer, 2, seq, payload)
            request = read_exact(master, 16)
            uart_seq = struct.unpack(">I", request[7:11])[0]
            assert uart_seq > last_uart_seq
            last_uart_seq = uart_seq
            assert request == uart_frame(5, 2, 2, uart_seq, bytes([1, index, int(on)]))
            if seq == 11:
                # 重复请求仍由原响应完成，其他序号收到忙错误，错误方向及序号都不得完成原请求。
                send_control(peer, 2, seq, payload)
                send_control(peer, 2, 99, payload)
                busy = response(peer)
                assert busy["seq"] == 99 and busy["src_id"] == 4
                assert busy["payload"]["message"] == "BCM_BUSY"
                os.write(master, uart_frame(2, 4, 3, uart_seq, bytes(4)))
                os.write(master, uart_frame(2, 5, 3, uart_seq + 1, bytes(4)))
                assert not select.select([peer], [], [], 0.15)[0]
            result = bytes.fromhex("01 03 EC 00") if seq == 30 else bytes(4)
            os.write(master, uart_frame(2, 5, 3, uart_seq, result))
            reply = response(peer)
            assert reply["src_id"] == 2 and reply["seq"] == seq
            assert reply["payload"]["error_code"] == (1004 if seq == 30 else 0)

    send_control(peer, 2, 45, payload)
    timed_out = read_exact(master, 16)
    timeout_reply = response(peer)
    assert timeout_reply["seq"] == 45 and timeout_reply["src_id"] == 4
    assert timeout_reply["payload"]["message"] == "BCM_TIMEOUT"
    os.write(master, uart_heartbeat(17))
    wait_for(log, b"type=4 seq=17", gateway)
    send_control(peer, 2, 45, payload)
    next_frame = read_exact(master, 16)
    assert next_frame[7:11] != timed_out[7:11]
    os.write(master, uart_frame(2, 5, 3, int.from_bytes(timed_out[7:11], "big"), bytes(4)))
    assert not select.select([peer], [], [], 0.15)[0]
    os.write(master, uart_frame(2, 5, 3, int.from_bytes(next_frame[7:11], "big"), bytes(4)))
    assert response(peer)["seq"] == 45


if __name__ == "__main__":
    main()

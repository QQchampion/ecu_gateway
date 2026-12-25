"""
该文件作用：通过真实 Gateway 的 TCP 接口测试 STM32 BCM 三色灯控制和响应。
沿用 tests/gateway_uart_pty_test.py 的分帧与注册方式，不启动模拟设备或操作串口。
"""

import json
import socket
import struct
import time


ADDRESS = ("127.0.0.1", 5000)
CLIENT, GATEWAY, BCM = 5, 4, 2
CONTROL_REQ, CONTROL_RESP, HEARTBEAT = 2, 3, 4
TIMEOUT = 4  # Gateway 等待 BCM 两秒，额外留出转发和调度时间。
LIGHTS = ("LOW_BEAM", "HIGH_BEAM", "POSITION")  # 对应板上的红、绿、蓝灯。


# 发送注册心跳或灯控请求（输入：连接、消息类型、序号和载荷；输出：无返回值，发送失败抛出异常）
def send_message(peer, kind, seq, payload):
    message = {"src_id": CLIENT, "dst_id": GATEWAY if kind == HEARTBEAT else BCM,
               "msg_type": kind, "seq": seq, "payload": payload}
    body = json.dumps(message, ensure_ascii=False).encode("utf-8")
    print("注册心跳" if kind == HEARTBEAT else "CONTROL_REQ", body.decode("utf-8"))
    # 四字节大端长度只计算 UTF-8 正文，不含长度字段自身。
    peer.settimeout(TIMEOUT)
    peer.sendall(struct.pack(">I", len(body)) + body)


# 按指定长度收齐 TCP 数据（输入：连接、字节数和截止时间；输出：字节串，超时或断连抛出异常）
def read_exact(peer, count, deadline):
    data = bytearray()
    while len(data) < count:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise socket.timeout()
        peer.settimeout(remaining)
        chunk = peer.recv(count - len(data))
        if not chunk:
            raise ConnectionError("Gateway 已关闭连接")
        data.extend(chunk)
    return bytes(data)


# 等待并显示本次控制结果（输入：连接和请求序号；输出：无返回值，响应异常时抛出异常）
def receive_result(peer, seq):
    # 分包和无关帧共用同一截止时间，避免持续收到零散数据时无限等待。
    deadline = time.monotonic() + TIMEOUT
    while True:
        size = struct.unpack(">I", read_exact(peer, 4, deadline))[0]
        if not 1 <= size <= 4096:
            raise ValueError(f"非法正文长度 {size}")
        reply = json.loads(read_exact(peer, size, deadline).decode("utf-8"))
        if not isinstance(reply, dict):
            raise ValueError("响应必须为 JSON 对象")
        # BCM 返回执行结果，Gateway 也可能代发离线、忙或超时错误。
        if (reply.get("msg_type") != CONTROL_RESP or reply.get("seq") != seq
                or reply.get("dst_id") != CLIENT or reply.get("src_id") not in (BCM, GATEWAY)):
            print("忽略不匹配的消息", reply)
            continue
        print("CONTROL_RESP", json.dumps(reply, ensure_ascii=False))
        payload = reply.get("payload")
        if not isinstance(payload, dict) or not {"result", "error_code", "message"} <= payload.keys():
            raise ValueError("控制响应载荷不完整")
        if reply["src_id"] == BCM and payload["result"] == "SUCCESS" and payload["error_code"] == 0:
            print("执行成功，BCM 已确认")
        elif payload["message"] == "BCM_TIMEOUT":
            print("Gateway 等待 BCM 响应超时，实际灯态未知")
        else:
            print(f"执行失败，错误码 {payload['error_code']}，{payload['message']}")
        return


# 注册客户端并逐条执行菜单命令（输入：无；输出：进程退出码，退出时关闭连接）
def main():
    stage = "连接 Gateway"
    try:
        with socket.create_connection(ADDRESS, timeout=TIMEOUT) as peer:
            seq = 1
            stage = "发送注册心跳"
            send_message(peer, HEARTBEAT, seq, {})
            print("注册无独立回包，请在 Gateway 日志确认 Registered: External Client")
            while True:
                print("\n1 红灯开启  2 红灯关闭\n3 绿灯开启  4 绿灯关闭\n5 蓝灯开启  6 蓝灯关闭\n0 退出")
                choice = input("请选择 > ").strip()
                if choice == "0":
                    return 0
                if choice not in ("1", "2", "3", "4", "5", "6"):
                    print("请输入 0 到 6 之间的单个数字")
                    continue
                index = int(choice) - 1
                payload = {"command": "SET_LIGHT", "light": LIGHTS[index // 2],
                           "state": "ON" if index % 2 == 0 else "OFF"}
                seq = seq % 0xFFFFFFFF + 1  # 协议使用非零的 32 位无符号序号。
                stage = f"发送 CONTROL_REQ，SEQ={seq}"
                send_message(peer, CONTROL_REQ, seq, payload)
                stage = f"等待 CONTROL_RESP，SEQ={seq}"
                receive_result(peer, seq)
    except (EOFError, KeyboardInterrupt):
        print("\n退出测试")
        return 0
    except socket.timeout:
        # 可能已读到半帧，关闭连接以免下次将剩余正文误当作长度头。
        print(f"{stage} 超时（{TIMEOUT} 秒），已断开，请检查 Gateway 日志后重新运行")
    except (OSError, ValueError) as exc:
        print(f"{stage} 失败，{exc}")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())

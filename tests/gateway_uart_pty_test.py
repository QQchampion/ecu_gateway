"""Verify a real Gateway receives UART data while TCP and timerfd are active."""

import json
import os
import pty
import socket
import struct
import subprocess
import sys
import tempfile
import time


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


def heartbeat(seq):
    return json.dumps(
        {"src_id": 1, "dst_id": 4, "msg_type": 4, "seq": seq, "payload": {}}
    ).encode()


def send_tcp(peer, seq):
    body = heartbeat(seq)
    peer.sendall(struct.pack(">I", len(body)) + body)


def main():
    master, slave = pty.openpty()
    try:
        with tempfile.TemporaryFile() as output:
            # Use independent file offsets while the subprocess writes.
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

                        # A legal but incomplete length encloses a valid heartbeat.
                        # Timerfd must expire the candidate and deliver that heartbeat.
                        os.write(master, bytes.fromhex("AA 55 04 00") + frame)
                        wait_for(log, b"timeouts=1", gateway)
                        log.seek(0)
                        assert log.read().count(b"UART received: src=BCM ECU") == 2

                        os.close(master)
                        master = -1
                        wait_for(log, b"UART disconnected", gateway)
                        send_tcp(peer, 2)
                        wait_for(log, b"Heartbeat: Power ECU", gateway)
            finally:
                gateway.terminate()
                gateway.wait(timeout=5)
    finally:
        if master >= 0:
            os.close(master)
        os.close(slave)
    print("PASS: Gateway UART delivery, shared timerfd recovery and TCP coexistence")


if __name__ == "__main__":
    main()

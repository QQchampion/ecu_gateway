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


gateway = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
sockets = []
log = ""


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
    expect("Gateway listening")
    power = connect()
    heartbeat(power, 1, 1)
    expect("Registered: Power ECU")
    start = time.monotonic()
    cluster = connect()
    heartbeat(cluster, 3, 1)
    expect("Registered: Cluster ECU")
    for seq in range(2, 5):
        time.sleep(0.8)
        heartbeat(power, 1, seq)
        expect_count("Heartbeat: Power ECU", seq - 1)
    collect(0.1)
    assert "State: Power ECU ONLINE -> DEGRADED" not in log
    expect("State: Cluster ECU ONLINE -> DEGRADED")
    expect("State: Power ECU ONLINE -> DEGRADED", 3.0)
    expect("State: Cluster ECU DEGRADED -> OFFLINE", 3.5)
    assert "State: Power ECU DEGRADED -> OFFLINE" not in log, "timers were not independent"
    expect("State: Power ECU DEGRADED -> OFFLINE", 3.5)
    assert time.monotonic() - start < 10, "timeout test took unexpectedly long"
    assert gateway.poll() is None
    heartbeat(cluster, 3, 2)
    expect("Heartbeat: Cluster ECU")
    heartbeat(cluster, 3, 3)
    expect("State: Cluster ECU OFFLINE -> ONLINE")
    power.close()
    expect("Disconnected: Power ECU")
    assert log.count("State: Cluster ECU ONLINE -> DEGRADED") == 1
    print("PASS: periodic heartbeats, independent 3s/6s timeouts, connected recovery, TCP disconnect")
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

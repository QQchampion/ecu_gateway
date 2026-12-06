import json
import os
import select
import socket
import struct
import subprocess
import sys
import time


def status(seq):
    body = json.dumps({"src_id": 1, "dst_id": 3, "msg_type": 1,
                       "seq": seq, "payload": {"speed_kmh": 60.0, "rpm": 2000,
                       "coolant_temp_c": 85.0, "engine_status": "RUNNING"}}).encode()
    return struct.pack("!I", len(body)) + body


def exact(sock, size):
    result = b""
    while len(result) < size:
        part = sock.recv(size - len(result))
        assert part, "Cluster closed during frame"
        result += part
    return result


listener = socket.socket()
listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
listener.bind(("127.0.0.1", 5000))
listener.listen(1)
cluster = subprocess.Popen([sys.argv[2]], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
try:
    listener.settimeout(2)
    peer, _ = listener.accept()
    with peer:
        peer.settimeout(2)
        times = []
        for seq in range(1, 5):
            length = struct.unpack("!I", exact(peer, 4))[0]
            heartbeat = json.loads(exact(peer, length))
            times.append(time.monotonic())
            assert heartbeat["msg_type"] == 4 and heartbeat["seq"] == seq
            # Keep STATUS arriving while the next heartbeat is due.
            frame = status(seq)
            peer.sendall(frame[:7])
            peer.sendall(frame[7:] + status(seq + 10))
        assert all(0.7 < b - a < 1.4 for a, b in zip(times, times[1:])), times
    out, err = cluster.communicate(timeout=2)
    assert cluster.returncode == 0, err.decode()
    assert out.count(b"STATUS seq=") == 8, out.decode()
finally:
    if cluster.poll() is None:
        cluster.terminate()
        cluster.communicate(timeout=2)
    listener.close()


def disconnect_case(data):
    server = socket.socket()
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", 5000))
    server.listen(1)
    client = subprocess.Popen([sys.argv[2]], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        server.settimeout(2)
        peer, _ = server.accept()
        with peer:
            peer.sendall(data)
            peer.shutdown(socket.SHUT_WR)
            out, err = client.communicate(timeout=3)
        return client.returncode, out, err
    finally:
        if client.poll() is None:
            client.terminate()
            client.communicate(timeout=2)
        server.close()


# More than one 256-byte recv is required; all complete frames must precede EOF.
complete = b"".join(status(seq) for seq in range(100, 120))
assert len(complete) > 256
code, out, err = disconnect_case(complete)
assert code == 0 and out.count(b"STATUS seq=") == 20, (code, out, err)

# EOF with an unfinished frame must remain an error.
code, out, err = disconnect_case(status(200)[:-5])
assert code == 1 and b"incomplete frame" in err, (code, out, err)

gateway = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
cluster = None
power = None
try:
    ready, _, _ = select.select([gateway.stdout], [], [], 2)
    assert ready and b"Gateway listening" in os.read(gateway.stdout.fileno(), 4096)
    cluster = subprocess.Popen([sys.argv[2]], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    power = subprocess.Popen([sys.argv[3]], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    time.sleep(7.5)
    assert cluster.poll() is None and power.poll() is None
    cluster.terminate()
    out, err = cluster.communicate(timeout=2)
    assert out.count(b"STATUS seq=") >= 6, (out.decode(), err.decode())
    ready, _, _ = select.select([gateway.stdout], [], [], 0.1)
    log = os.read(gateway.stdout.fileno(), 65536).decode() if ready else ""
    assert "State: Cluster ECU ONLINE -> DEGRADED" not in log
    assert "State: Cluster ECU DEGRADED -> OFFLINE" not in log
    print("PASS: Cluster periodic heartbeat, STATUS decoding, disconnect, and >6s Gateway integration")
finally:
    if cluster and cluster.poll() is None:
        cluster.terminate()
        cluster.communicate(timeout=2)
    if power:
        power.terminate()
        power.communicate(timeout=2)
    gateway.terminate()
    gateway.communicate(timeout=2)

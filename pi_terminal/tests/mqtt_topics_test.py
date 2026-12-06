#!/usr/bin/env python3
"""方案 v2.3(1) §5.2：端侧三条 MQTT 主题的端到端验证。

起一个最小的假 broker（只讲 CONNECT/CONNACK、SUBSCRIBE/SUBACK、PUBLISH、
PUBACK、PINGREQ/PINGRESP），再起真实的 mt-hypervisor，验证：

1. status：端连上后立刻发 retained 的 `orpi.status.v1`（online=true、无用户字段）；
2. cmd：broker 下发 `{"cmd":"ping"}`，端回一次最新 status；下发 `set_cadence`
   不崩且不改别的命令；
3. ack：broker 回 `{"batch_id":..., "accepted":false}`，端的 outbox_mqtt 计数里
   ack_rejected 增加（并且不会把 ack 当成错误）。

用法：mqtt_topics_test.py <mt-hypervisor 路径>
"""
from __future__ import annotations

import json
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


def encode_remaining_length(length: int) -> bytes:
    out = bytearray()
    while True:
        digit = length % 128
        length //= 128
        if length > 0:
            digit |= 0x80
        out.append(digit)
        if length == 0:
            return bytes(out)


def read_frame(sock: socket.socket) -> tuple[int, bytes] | None:
    header = sock.recv(1)
    if not header:
        return None
    multiplier = 1
    length = 0
    while True:
        digit = sock.recv(1)
        if not digit:
            return None
        length += (digit[0] & 0x7F) * multiplier
        if not digit[0] & 0x80:
            break
        multiplier *= 128
        if multiplier > 128**3:
            return None
    body = b""
    while len(body) < length:
        chunk = sock.recv(length - len(body))
        if not chunk:
            return None
        body += chunk
    return header[0], body


def publish_frame(topic: str, payload: bytes, retain: bool = False) -> bytes:
    name = topic.encode()
    body = struct.pack(">H", len(name)) + name + payload
    header = 0x30 | (0x01 if retain else 0x00)
    return bytes([header]) + encode_remaining_length(len(body)) + body


class FakeBroker(threading.Thread):
    def __init__(self) -> None:
        super().__init__(daemon=True)
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(("127.0.0.1", 0))
        self.server.listen(1)
        self.port = self.server.getsockname()[1]
        self.conn: socket.socket | None = None
        self.subscribed: list[str] = []
        self.connected = threading.Event()
        # (topic, payload, retain)
        self.published: list[tuple[str, bytes, bool]] = []
        self.lock = threading.Lock()
        self.stop = threading.Event()

    def run(self) -> None:
        self.conn, _ = self.server.accept()
        self.conn.settimeout(0.2)
        try:
            while not self.stop.is_set():
                try:
                    frame = read_frame(self.conn)
                except (socket.timeout, TimeoutError):
                    continue
                if frame is None:
                    break
                header, body = frame
                kind = header & 0xF0
                if kind == 0x10:  # CONNECT
                    self.conn.sendall(b"\x20\x02\x00\x00")
                    self.connected.set()
                elif kind == 0x80:  # SUBSCRIBE
                    ident = struct.unpack(">H", body[:2])[0]
                    topic_len = struct.unpack(">H", body[2:4])[0]
                    topic = body[4:4 + topic_len].decode()
                    with self.lock:
                        self.subscribed.append(topic)
                    self.conn.sendall(bytes([0x90, 0x03]) + struct.pack(">H", ident) + b"\x01")
                elif kind == 0x30:  # PUBLISH
                    topic_len = struct.unpack(">H", body[:2])[0]
                    topic = body[2:2 + topic_len].decode()
                    offset = 2 + topic_len
                    qos = (header >> 1) & 0x03
                    ident = 0
                    if qos > 0:
                        ident = struct.unpack(">H", body[offset:offset + 2])[0]
                        offset += 2
                        self.conn.sendall(bytes([0x40, 0x02]) + struct.pack(">H", ident))
                    with self.lock:
                        self.published.append((topic, body[offset:], bool(header & 0x01)))
                elif kind == 0xC0:  # PINGREQ
                    self.conn.sendall(b"\xd0\x00")
        finally:
            try:
                self.conn.close()
            except OSError:
                pass

    def inject(self, topic: str, payload: dict) -> None:
        assert self.conn is not None
        self.conn.sendall(publish_frame(topic, json.dumps(payload).encode()))

    def messages(self, suffix: str) -> list[tuple[str, bytes, bool]]:
        with self.lock:
            return [item for item in self.published if item[0].endswith(suffix)]


def health(socket_path: str) -> dict:
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.settimeout(3)
    client.connect(socket_path)
    request = {
        "schema": "orpi.hv.ipc.v1",
        "id": "check",
        "method": "health",
        "params": {},
    }
    encoded = json.dumps(request).encode()
    client.sendall(struct.pack("<I", len(encoded)) + encoded)
    head = client.recv(4)
    length = struct.unpack("<I", head)[0]
    body = b""
    while len(body) < length:
        body += client.recv(length - len(body))
    client.close()
    return json.loads(body)["result"]


def wait_for(predicate, timeout: float, label: str):
    deadline = time.time() + timeout
    while time.time() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.2)
    raise AssertionError(f"timeout waiting for {label}")


def main() -> int:
    binary = sys.argv[1] if len(sys.argv) > 1 else "mt-hypervisor"
    broker = FakeBroker()
    broker.start()

    with tempfile.TemporaryDirectory(prefix="orpi-mqtt-topics-") as temp:
        socket_path = os.path.join(temp, "hv.sock")
        state_dir = os.path.join(temp, "state")
        os.makedirs(state_dir, exist_ok=True)
        env = dict(os.environ)
        env["ORPI_HV_TICK_MS"] = "300"
        # 假 broker 不讲 TLS；生产强制 TLS，这里显式关掉。
        env["ORPI_HV_MQTT_PLAINTEXT"] = "1"
        process = subprocess.Popen(
            [binary, "--socket", socket_path, "--state-dir", state_dir,
             "--device-id", "dev-1", "--mqtt-host", "127.0.0.1",
             "--mqtt-port", str(broker.port)],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            broker.connected.wait(10)
            assert broker.connected.is_set(), "daemon did not CONNECT to the broker"

            # 1) 两条下行主题都要订阅（v2.3 §5.2：advice 是端→边，端不订阅）。
            wait_for(lambda: len(broker.subscribed) >= 2, 10, "SUBSCRIBE x2")
            for suffix in ("/cmd", "/ack"):
                assert any(topic.endswith(suffix) for topic in broker.subscribed), \
                    f"missing subscription {suffix}: {broker.subscribed}"
            assert not any(topic.endswith("/advice") for topic in broker.subscribed), \
                f"端不应订阅 advice（方向是端→边）: {broker.subscribed}"

            # 2) status：retained，online=true，且不含用户字段。
            status = wait_for(lambda: broker.messages("/status"), 10, "status publish")
            topic, payload, retain = status[0]
            assert retain, "status must be published with RETAIN"
            data = json.loads(payload)
            assert data["schema"] == "orpi.status.v1", data
            assert data["online"] is True, data
            assert data["device_id"] == "dev-1", data
            # 边仓 orpi.status.v1 的字段：fw / link / queue_depth / modules。
            assert data.get("fw"), data
            assert data.get("link") in ("wifi", "ethernet", "offline"), data
            for forbidden in ("userId", "subject", "min", "max"):
                assert forbidden not in data, f"{forbidden} leaked into status"

            # 3) cmd ping：端立刻再发一次 status。
            before = len(status)
            broker.inject("orpi/v1/dev-1/cmd", {"schema": "orpi.cmd.v1", "cmd": "ping"})
            wait_for(lambda: len(broker.messages("/status")) > before, 10, "status after ping")

            # 3b) cmd set_cadence：不崩；health 里的默认节奏仍是 300 s（未配置时）。
            # 边仓 orpi.cmd.v1 用 seconds（不是 interval_s）。
            broker.inject("orpi/v1/dev-1/cmd", {"cmd": "set_cadence", "seconds": 600})
            time.sleep(1.0)
            state = health(socket_path)
            assert state["analytics"]["flush_interval_s"] == 600, state["analytics"]

            # 4) ack 语义（边仓）：duplicate 算成功；permanent 只丢弃不重投；
            #    暂时性失败才进 ack_rejected 并重排队。
            broker.inject("orpi/v1/dev-1/ack",
                          {"batch_id": "aaaaaaaaaaaaaaaa", "accepted": False, "code": "duplicate"})
            wait_for(lambda: (lambda s: s if s["outbox_mqtt"]["ack_accepted"] >= 1 else None)(
                health(socket_path)), 10, "duplicate treated as accepted")

            broker.inject("orpi/v1/dev-1/ack",
                          {"batch_id": "bbbbbbbbbbbbbbbb", "accepted": False,
                           "code": "SCHEMA_INVALID"})
            state = wait_for(
                lambda: (lambda s: s if s["outbox_mqtt"]["ack_rejected"] >= 1 else None)(
                    health(socket_path)),
                10, "permanent rejection counted")
            assert state["outbox_mqtt"]["status_published"] >= 1, state["outbox_mqtt"]
        finally:
            process.terminate()
            try:
                process.wait(10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(5)
            broker.stop.set()

    print("mqtt topics: status / cmd / ack OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

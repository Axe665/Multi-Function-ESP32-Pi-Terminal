#!/usr/bin/env python3
"""方案 §8.5 演示数据：5 个演示用户、7 天血压记录，经 HyperVisor IPC 注入。

- 不写用户库（L0 不落盘）；只进 daemon 特征库与 analytics（演示模式）；
- 走 `record` 的 backfill 通道，7 天同时段基线可用；
- 需要 daemon 已启动（用户级或 `--socket` 指定）。

用法：
  tools/demo/seed_demo_data.py [--socket PATH] [--days 7] [--seed 42]
"""
import argparse
import json
import os
import random
import socket
import struct
import time
import uuid

SCHEMA = "orpi.hv.ipc.v1"


def default_socket() -> str:
    runtime = os.environ.get("XDG_RUNTIME_DIR", "")
    return os.path.join(runtime, "mt-hypervisor", "hypervisor.sock")


def call(sock: socket.socket, method: str, params: dict) -> dict:
    request = {"schema": SCHEMA, "id": str(uuid.uuid4()), "method": method, "params": params}
    body = json.dumps(request, ensure_ascii=False).encode()
    sock.sendall(struct.pack("<I", len(body)) + body)
    header = sock.recv(4)
    if len(header) < 4:
        raise RuntimeError("daemon closed the connection")
    size = struct.unpack("<I", header)[0]
    buffer = b""
    while len(buffer) < size:
        chunk = sock.recv(size - len(buffer))
        if not chunk:
            raise RuntimeError("short frame")
        buffer += chunk
    return json.loads(buffer)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--socket", default=os.environ.get("ORANGE_PI_HYPERVISOR_SOCKET", ""))
    parser.add_argument("--days", type=int, default=7)
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()
    path = args.socket or default_socket()
    if not os.path.exists(path):
        print(f"找不到 HV socket：{path}", flush=True)
        return 2

    rng = random.Random(args.seed)
    now = int(time.time() * 1000)
    injected = 0
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.connect(path)
        for index in range(1, 6):
            user = f"demo-{index:02d}"
            hello = call(sock, "hello", {"uid": user, "protocol_versions": [1]})
            if not hello.get("ok"):
                print(f"hello 失败 {user}: {hello.get('error')}")
                return 1
            for day in range(args.days):
                for slot in (8, 20):  # 早晚各一次，凑 7 天同时段基线
                    ts = now - day * 86400000 - (23 - slot) * 3600000
                    systolic = rng.randint(118, 152)
                    payload = {
                        "systolic": systolic,
                        "diastolic": rng.randint(72, 96),
                        "pulse": rng.randint(62, 96),
                        "unit": "mmHg",
                    }
                    response = call(sock, "record", {
                        "record": "measurement.blood_pressure",
                        "module_id": 83,
                        "instance": "demo-bp",
                        "kind": "sample",
                        "schema_version": "1",
                        "recorded_at": ts,
                        "source": "demo",
                        "payload": payload,
                        "backfill": True,
                    })
                    if not response.get("ok"):
                        print(f"record 失败 {user}: {response.get('error')}")
                        return 1
                    injected += 1
    print(f"已注入 {injected} 条演示记录（5 用户 × {args.days} 天）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

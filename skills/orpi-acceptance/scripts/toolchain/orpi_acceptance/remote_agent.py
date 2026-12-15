#!/usr/bin/env python3
"""Small remote helper for the acceptance toolchain.

This file is uploaded to the Pi and executed there. It only talks to the
mt-hypervisor Unix socket; it does not read or print PINs, user records, or
the device key.
"""
from __future__ import annotations

import base64
import hashlib
import hmac
import json
import socket
import struct
import sys
import time
import uuid
from typing import Any

SCHEMA = "orpi.hv.ipc.v1"
MAX_FRAME = 65536


def send_request(sock: socket.socket, method: str, params: dict[str, Any]) -> str:
    request_id = str(uuid.uuid4())
    payload = json.dumps(
        {"schema": SCHEMA, "id": request_id, "method": method, "params": params},
        separators=(",", ":"),
    ).encode("utf-8")
    if len(payload) > MAX_FRAME:
        raise ValueError("request frame too large")
    sock.sendall(struct.pack("<I", len(payload)) + payload)
    return request_id


def recv_frame(sock: socket.socket) -> dict[str, Any]:
    header = b""
    while len(header) < 4:
        chunk = sock.recv(4 - len(header))
        if not chunk:
            raise EOFError("socket closed")
        header += chunk
    length = struct.unpack("<I", header)[0]
    if length == 0 or length > MAX_FRAME:
        raise ValueError("invalid frame length")
    data = b""
    while len(data) < length:
        chunk = sock.recv(length - len(data))
        if not chunk:
            raise EOFError("socket closed")
        data += chunk
    obj = json.loads(data.decode("utf-8"))
    if not isinstance(obj, dict) or obj.get("schema") != SCHEMA:
        raise ValueError("invalid IPC frame schema")
    return obj


class Assembler:
    """Reassembles fragmented IPC messages (same envelope as HypervisorIpc.cpp)."""

    def __init__(self) -> None:
        self.parts: dict[str, dict[str, Any]] = {}

    def feed(self, frame: dict[str, Any]) -> dict[str, Any] | None:
        frag = frame.get("frag")
        if not isinstance(frag, dict):
            return frame
        msg_id = str(frag.get("msg", ""))
        seq = int(frag.get("seq", -1))
        total = int(frag.get("total", -1))
        data = str(frag.get("data", ""))
        if not msg_id or total < 2 or seq < 0 or seq >= total or not data:
            raise ValueError("invalid fragment")
        entry = self.parts.setdefault(msg_id, {"total": total, "parts": {}})
        if entry["total"] != total:
            raise ValueError("fragment total mismatch")
        entry["parts"][seq] = base64.b64decode(data)
        if len(entry["parts"]) < total:
            return None
        raw = b"".join(entry["parts"][i] for i in range(total))
        self.parts.pop(msg_id, None)
        obj = json.loads(raw.decode("utf-8"))
        if not isinstance(obj, dict) or obj.get("schema") != SCHEMA:
            raise ValueError("invalid reassembled IPC schema")
        return obj


def recv_message(sock: socket.socket, assembler: Assembler) -> dict[str, Any]:
    while True:
        frame = recv_frame(sock)
        msg = assembler.feed(frame)
        if msg is not None:
            return msg


def call_sync(sock: socket.socket, assembler: Assembler, method: str, params: dict[str, Any]) -> dict[str, Any]:
    request_id = send_request(sock, method, params)
    while True:
        message = recv_message(sock, assembler)
        if message.get("id") == request_id:
            return message


def open_socket(payload: dict[str, Any]) -> socket.socket:
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(float(payload.get("connect_timeout", 30)))
    sock.connect(str(payload["socket"]))
    return sock


def hello(sock: socket.socket, assembler: Assembler, uid: str, state_dir: str) -> dict[str, Any]:
    key_path = str(payload_state_dir(state_dir) / "device-key")
    key = bytes.fromhex(open(key_path, encoding="utf-8").read().strip())
    session = str(uuid.uuid4())
    exp = int(time.time() * 1000) + 3600 * 1000
    signature = hmac.new(key, f"{session}|{uid}|{exp}".encode(), hashlib.sha256).hexdigest()
    return call_sync(
        sock,
        assembler,
        "hello",
        {
            "uid": uid,
            "user_id": uid,
            "session": session,
            "exp": exp,
            "sig": signature,
            "protocol_versions": [1],
            "locale": "zh_CN",
        },
    )


def payload_state_dir(state_dir: str):
    from pathlib import Path

    return Path(state_dir)


def record_payload(payload: dict[str, Any], uid: str) -> dict[str, Any]:
    module = int(payload["module"])
    record = str(payload["record"])
    instance = str(payload["instance"])
    values = payload.get("values") or {}
    count = max(1, int(payload.get("count", 1)))
    spacing_ms = max(0, int(payload.get("spacing_ms", 0)))
    base = int(time.time() * 1000)
    out = []
    for index in range(count):
        ts = base - (count - 1 - index) * spacing_ms
        params = {
            "record": record,
            "module_id": module,
            "instance": instance,
            "recorded_at": ts,
            "kind": "sample",
            "schema_version": 1,
            "source": "script",
            "payload": values,
        }
        out.append(params)
    return {"module": module, "record": record, "instance": instance, "count": count, "spacing_ms": spacing_ms, "samples": out}


def op_health(payload: dict[str, Any]) -> Any:
    sock = open_socket(payload)
    assembler = Assembler()
    try:
        return call_sync(sock, assembler, "health", {})
    finally:
        sock.close()


def op_features(payload: dict[str, Any]) -> Any:
    sock = open_socket(payload)
    assembler = Assembler()
    try:
        uid = str(payload["uid"])
        hello_resp = hello(sock, assembler, uid, str(payload["state_dir"]))
        if not hello_resp.get("ok"):
            return hello_resp
        return call_sync(
            sock,
            assembler,
            "features.req",
            {"module_id": int(payload["module"]), "window_ms": int(payload["window_ms"])},
        )
    finally:
        sock.close()


def op_inject(payload: dict[str, Any]) -> Any:
    uids = payload.get("uids") or [payload.get("uid")]
    uids = [str(u) for u in uids if u]
    if not uids:
        raise ValueError("uid is required")
    results: list[dict[str, Any]] = []
    for uid in uids:
        sock = open_socket(payload)
        assembler = Assembler()
        try:
            hello_resp = hello(sock, assembler, uid, str(payload["state_dir"]))
            if not hello_resp.get("ok"):
                results.append({"uid": uid, "ok": False, "hello": hello_resp})
                continue
            record = record_payload(payload, uid)
            records = record["samples"]
            accepted = 0
            errors: list[Any] = []
            for params in records:
                resp = call_sync(sock, assembler, "record", params)
                if resp.get("ok"):
                    accepted += 1
                else:
                    errors.append(resp.get("error"))
            results.append(
                {
                    "uid": uid,
                    "ok": accepted == len(records),
                    "accepted": accepted,
                    "total": len(records),
                    "errors": errors,
                    "module": record["module"],
                    "record": record["record"],
                }
            )
        finally:
            sock.close()
    return {"ok": all(r.get("ok") for r in results), "results": results}


def op_advice(payload: dict[str, Any]) -> Any:
    sock = open_socket(payload)
    sock.settimeout(float(payload.get("connect_timeout", 30)))
    assembler = Assembler()
    try:
        uid = str(payload["uid"])
        hello_resp = hello(sock, assembler, uid, str(payload["state_dir"]))
        if not hello_resp.get("ok"):
            return hello_resp
        request_id = str(uuid.uuid4())
        timeout_ms = int(payload.get("timeout_ms", 30000))
        params = {
            "module_id": int(payload["module"]),
            "window_ms": int(payload["window_ms"]),
            "request_id": request_id,
            "timeout_ms": timeout_ms,
            "rewrite": bool(payload.get("rewrite", False)),
        }
        sock.settimeout(max(10.0, timeout_ms / 1000.0 + 30.0))
        req_id = send_request(sock, "advice.req", params)
        initial: dict[str, Any] | None = None
        while True:
            message = recv_message(sock, assembler)
            if message.get("id") == req_id:
                initial = message
                result = message.get("result") or {}
                if message.get("ok") and result.get("status") == "pending":
                    continue
                return message
            result = message.get("result") or {}
            if result.get("request_id") == request_id and not result.get("night"):
                return message
    finally:
        sock.close()


def op_night(payload: dict[str, Any]) -> Any:
    sock = open_socket(payload)
    assembler = Assembler()
    try:
        uid = str(payload["uid"])
        hello_resp = hello(sock, assembler, uid, str(payload["state_dir"]))
        if not hello_resp.get("ok"):
            return hello_resp
        params = {
            "enabled": bool(payload.get("enabled", True)),
            "start_min": int(payload["start_min"]),
            "end_min": int(payload["end_min"]),
            "users": int(payload.get("users", 1)),
            "user_ids": list(payload.get("user_ids") or []),
        }
        return call_sync(sock, assembler, "advice.night", params)
    finally:
        sock.close()


def op_report(payload: dict[str, Any]) -> Any:
    sock = open_socket(payload)
    assembler = Assembler()
    try:
        uid = str(payload["uid"])
        hello_resp = hello(sock, assembler, uid, str(payload["state_dir"]))
        if not hello_resp.get("ok"):
            return hello_resp
        return call_sync(sock, assembler, "report.now", {"reason": str(payload.get("reason", "manual"))})
    finally:
        sock.close()


def main() -> int:
    try:
        raw = sys.argv[1] if len(sys.argv) > 1 else ""
        payload = json.loads(base64.b64decode(raw).decode("utf-8")) if raw else json.loads(sys.stdin.read())
        op = payload.get("op")
        handlers = {
            "health": op_health,
            "features": op_features,
            "inject": op_inject,
            "advice": op_advice,
            "night": op_night,
            "report": op_report,
        }
        if op not in handlers:
            raise ValueError(f"unknown op: {op}")
        result = handlers[op](payload)
        print(json.dumps(result, ensure_ascii=False))
        return 0
    except Exception as exc:  # noqa: BLE001 - helper returns a JSON error to caller
        print(json.dumps({"ok": False, "error": {"code": "HELPER_ERROR", "message": str(exc)}}, ensure_ascii=False))
        return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""端 → 边 → 云 建议链路测试（v2.3 §4.3-3 / §4.5 / §4.7 / §5.7）。

在**树莓派上**跑，因为它要验证的正是端侧那套 mTLS 材料与配对地址：

    python3 tools/test_advice_chain.py
    python3 tools/test_advice_chain.py --endpoint https://192.168.77.2:8443/v1/model/trend
    python3 tools/test_advice_chain.py --skip-cloud      # 只测边的契约与边界

覆盖：
  01 无客户端证书        → TLS 层就拒绝（边 mTLS 是硬门槛）
  02 合法 L1-out 请求    → 200 + items 非空 + 字段齐全 + 时延
  03 request_id 非 UUID  → 422 SCHEMA_INVALID（历史缺陷：宿主发 "42" 导致全链路静默）
  04 载荷夹带原始字段    → 422 RAW_PAYLOAD_REJECTED（min/max 不得出端）
  05 window_ms 非 5 分钟倍数 → 422 SCHEMA_INVALID
  06 metrics 为空        → 422 SCHEMA_INVALID
  07 schema 写错         → 422 SCHEMA_INVALID
  08 明文口（8001）调同一端点 → 401 MTLS_REQUIRED（不能给内网任何人转发额度）

退出码：0 全过；1 有失败。
"""
from __future__ import annotations

import argparse
import json
import os
import socket
import ssl
import sys
import time
import urllib.error
import urllib.request
import uuid

DEFAULT_ENDPOINT = "https://192.168.77.2:8443/v1/model/trend"

# 端侧可能的两套证书位置：配对签发（优先）与部署时手工放置
CANDIDATE_CERT_DIRS = (
    os.path.expanduser(
        "~/pi_debug/complex_qml_20261009/xdg/ModularTerminal/OrangePiTerminal"),
    os.path.expanduser("~/.config/orange-pi-terminal/l1out"),
)

BASE_METRIC = {
    "metric": "measurement.blood_pressure.systolic",
    "window_ms": 86400000,
    "n": 9,
    "mean": 150.4,
    "slope": 1.1,
    "z": 2.2,
}


def payload(**overrides) -> dict:
    body = {
        "schema": "orpi.model.request.v1",
        "request_id": str(uuid.uuid4()),
        "task": "trend_advice",
        "data_class": "L1-out",
        "metrics": [dict(BASE_METRIC)],
        "locale": "zh-CN",
        "max_tokens": 256,
    }
    body.update(overrides)
    return body


def find_material(explicit: str | None, name: str, ca: bool = False) -> str | None:
    if explicit:
        return explicit
    for directory in CANDIDATE_CERT_DIRS:
        path = os.path.join(directory, name)
        if os.path.isfile(path):
            return path
    return None


def ssl_context(ca: str, cert: str | None, key: str | None) -> ssl.SSLContext:
    ctx = ssl.create_default_context(cafile=ca)
    if cert and key:
        ctx.load_cert_chain(cert, key)
    return ctx


def post(url: str, body: dict, ctx: ssl.SSLContext | None, timeout: float = 45.0):
    """返回 (status, payload_dict_or_text, elapsed)。网络异常向上抛。"""
    data = json.dumps(body, ensure_ascii=False).encode()
    req = urllib.request.Request(url, data=data,
                                headers={"content-type": "application/json"},
                                method="POST")
    started = time.time()
    # 明文入口（8001）不能带 SSL context，否则 urlopen 直接 ValueError。
    kwargs = {"timeout": timeout}
    if url.startswith("https://"):
        kwargs["context"] = ctx
    try:
        with urllib.request.urlopen(req, **kwargs) as resp:
            raw = resp.read().decode("utf-8", "replace")
            status = resp.status
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        status = e.code
    elapsed = time.time() - started
    try:
        parsed = json.loads(raw)
    except ValueError:
        parsed = raw
    return status, parsed, elapsed


def detail_code(parsed) -> str:
    """从 FastAPI 的 detail 里取业务错误码（可能是对象也可能是字符串）。"""
    if isinstance(parsed, dict):
        detail = parsed.get("detail", parsed)
        if isinstance(detail, dict):
            return str(detail.get("code", ""))
        if isinstance(detail, list) and detail and isinstance(detail[0], dict):
            return str(detail[0].get("type", ""))
        return str(detail)
    return ""


class Runner:
    def __init__(self) -> None:
        self.passed = 0
        self.failed = 0

    def report(self, index: str, title: str, ok: bool, note: str = "") -> None:
        mark = "\033[32mPASS\033[0m" if ok else "\033[31mFAIL\033[0m"
        print(f"[{mark}] {index} {title}" + (f"  —— {note}" if note else ""))
        if ok:
            self.passed += 1
        else:
            self.failed += 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--endpoint", default=DEFAULT_ENDPOINT)
    ap.add_argument("--ca")
    ap.add_argument("--cert")
    ap.add_argument("--key")
    ap.add_argument("--plain", default="http://192.168.77.2:8001/api/v1/model/advice",
                    help="边的明文入口（用来验证它必须拒绝 mTLS 请求）")
    ap.add_argument("--skip-cloud", action="store_true",
                    help="只验证边侧契约，不要求云端真的生成")
    args = ap.parse_args()

    ca = find_material(args.ca, "ca.crt")
    cert = find_material(args.cert, "device.crt") or find_material(args.cert, "edge-device.crt")
    key = find_material(args.key, "device.key") or find_material(args.key, "edge-device.key")
    if not ca or not os.path.isfile(ca):
        print(f"找不到 CA 证书（--ca 指定，或放在 {CANDIDATE_CERT_DIRS[0]}）")
        return 2
    if not cert or not key:
        print("找不到客户端证书/私钥（配对签发的 edge-device.crt/.key）")
        return 2

    print(f"endpoint : {args.endpoint}")
    print(f"ca       : {ca}")
    print(f"cert     : {cert}")
    print(f"key      : {key}")
    print("-" * 72)

    r = Runner()
    ctx = ssl_context(ca, cert, key)

    # ---- 01 无客户端证书：TLS 握手必须失败 ----
    try:
        post(args.endpoint, payload(), ssl_context(ca, None, None), timeout=10)
        r.report("01", "无客户端证书被拒绝", False, "居然连上了")
    except ssl.SSLError as e:
        r.report("01", "无客户端证书被拒绝", True, f"{type(e).__name__}")
    except (urllib.error.URLError, socket.timeout, ConnectionError) as e:
        r.report("01", "无客户端证书被拒绝", True, f"{type(e).__name__}")

    # ---- 02 合法请求 ----
    try:
        status, parsed, elapsed = post(args.endpoint, payload(), ctx,
                                       timeout=90 if not args.skip_cloud else 20)
    except (urllib.error.URLError, ssl.SSLError, socket.timeout) as e:
        r.report("02", "合法 L1-out 请求", False, f"请求失败 {type(e).__name__}: {e}")
        return 1
    if status == 200 and isinstance(parsed, dict):
        items = parsed.get("items") or []
        fields_ok = all(k in items[0] for k in ("text", "risk", "confidence", "metric")) if items else False
        model = parsed.get("model", "")
        ok = bool(items) and fields_ok
        note = f"{len(items)} 条, {elapsed:.2f}s, model={model or '?'}"
        if items:
            note += f", 「{str(items[0].get('text', ''))[:24]}…」"
        r.report("02", "合法 L1-out 请求", ok, note)
    elif status in (503, 502) or status >= 500:
        r.report("02", "合法 L1-out 请求", args.skip_cloud,
                 f"云端不可用 HTTP {status}（--skip-cloud 下算通过）")
    else:
        r.report("02", "合法 L1-out 请求", False, f"HTTP {status}: {str(parsed)[:120]}")

    # ---- 03~07 契约校验 ----
    cases = [
        ("03", "request_id 非 UUID → 422", payload(request_id="42"), 422, "SCHEMA_INVALID"),
        ("04", "夹带原始字段 min → 422", None, 422, "RAW_PAYLOAD_REJECTED"),
        ("05", "window_ms 非 5 分钟倍数 → 422", None, 422, "SCHEMA_INVALID"),
        ("06", "metrics 为空 → 422", payload(metrics=[]), 422, "SCHEMA_INVALID"),
        ("07", "schema 写错 → 422", payload(schema="orpi.model.request.v2"), 422, "SCHEMA_INVALID"),
    ]
    with_raw = payload()
    with_raw["metrics"][0]["min"] = 90
    bad_window = payload()
    bad_window["metrics"][0]["window_ms"] = 123456

    for index, title, body, want_status, want_code in cases:
        if body is None:
            body = with_raw if "min" in title else bad_window
        try:
            status, parsed, _ = post(args.endpoint, body, ctx, timeout=20)
        except (urllib.error.URLError, ssl.SSLError, socket.timeout) as e:
            r.report(index, title, False, f"请求失败 {type(e).__name__}")
            continue
        code = detail_code(parsed)
        ok = status == want_status and (want_code in code or code == want_code)
        r.report(index, title, ok, f"HTTP {status}, code={code or '-'}")

    # ---- 08 明文入口必须拒绝 ----
    try:
        status, parsed, _ = post(args.plain, payload(), None, timeout=15)
        code = detail_code(parsed)
        ok = status == 401 and "MTLS" in code.upper()
        r.report("08", "明文 8001 入口拒绝 mTLS 请求", ok, f"HTTP {status}, code={code or '-'}")
    except (urllib.error.URLError, ssl.SSLError, socket.timeout) as e:
        # 明文口若根本没监听，也算这条边界成立不了，要显式报出来
        r.report("08", "明文 8001 入口拒绝 mTLS 请求", False, f"连不上明文口: {type(e).__name__}")

    print("-" * 72)
    total = r.passed + r.failed
    print(f"通过 {r.passed}/{total}" + ("" if r.failed == 0 else f"，失败 {r.failed}"))
    return 0 if r.failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())

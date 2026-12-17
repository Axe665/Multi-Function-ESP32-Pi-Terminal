#!/usr/bin/env python3
"""trend-mlp 的行 JSON 后端（方案 §4.3 增强路径）。

协议（stdin/stdout 各一行 JSON）：
  {"op":"infer","model":"trend-mlp","input":{"metric":"bp.systolic","module_id":83,
   "windows":{"5m":{"n":..,"mean":..,"std":..,"slope":..,"z":..,"window_ms":..}, ...}}}
  → {"ok":true,"score":0.72}
  → {"ok":false,"reason":"model_missing"|"onnxruntime_missing"|"..."}

产物（trend-mlp.onnx，24 窗口 → 未来 6 h 趋势分）不在本仓库，训练规格见
早期开发日志（已移除）。没有产物或缺 onnxruntime 时明确返回 ok=false，宿主按
§4.3 回退规则 + shared student，不会把「没模型」误当「趋势平稳」。
"""
from __future__ import annotations

import json
import os
import sys

WINDOW_ORDER = ("5m", "1h", "24h")
HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_MODEL = os.environ.get(
    "ORPI_TREND_MODEL_PATH",
    "/opt/orange-pi-terminal/share/orange-pi-terminal/models/trend-mlp.onnx")


def load_session(model_path: str):
    try:
        import onnxruntime as ort  # type: ignore
    except Exception:  # noqa: BLE001
        return None, "onnxruntime_missing"
    if not os.path.exists(model_path):
        return None, "model_missing"
    try:
        options = ort.SessionOptions()
        options.intra_op_num_threads = 2
        session = ort.InferenceSession(model_path, options,
                                       providers=["CPUExecutionProvider"])
    except Exception as exc:  # noqa: BLE001
        return None, f"load_failed: {type(exc).__name__}"
    return session, ""


def feature_vector(payload: dict) -> list[float]:
    """24 维：三个窗口 × (n, mean, std, slope, z) 再补常数项 / 归一化。
    输入口径与早期开发日志（已移除）的训练规格一致；模型不在时不会走到这里。"""
    windows = payload.get("windows") or {}
    values: list[float] = []
    for name in WINDOW_ORDER:
        window = windows.get(name) or {}
        values.extend([
            float(window.get("n", 0)) / 100.0,
            float(window.get("mean", 0)) / 200.0,
            float(window.get("std", 0)) / 50.0,
            float(window.get("slope", 0)),
            float(window.get("z", 0)) / 3.0,
        ])
    # 余下维度补 0，保证 24 维定长（多指标 head 训练时再扩）。
    while len(values) < 24:
        values.append(0.0)
    return values[:24]


def main() -> int:
    session = None
    load_error = ""
    model_path = None
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            request = json.loads(line)
        except Exception:  # noqa: BLE001
            print(json.dumps({"ok": False, "reason": "bad_json"}), flush=True)
            continue
        if request.get("op") != "infer":
            print(json.dumps({"ok": False, "reason": "unsupported_op"}), flush=True)
            continue
        requested = request.get("model_path") or DEFAULT_MODEL
        if session is None or requested != model_path:
            session, load_error = load_session(requested)
            model_path = requested
        if session is None:
            print(json.dumps({"ok": False, "reason": load_error}), flush=True)
            continue
        import numpy as np  # type: ignore

        payload = request.get("input") or {}
        vector = np.asarray([feature_vector(payload)], dtype=np.float32)
        try:
            outputs = session.run(None, {session.get_inputs()[0].name: vector})
            score = float(np.asarray(outputs[0]).reshape(-1)[0])
        except Exception as exc:  # noqa: BLE001
            print(json.dumps({"ok": False, "reason": f"infer_failed: {type(exc).__name__}"}),
                  flush=True)
            continue
        print(json.dumps({"ok": True, "score": max(0.0, min(1.0, score))}), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""advice-270m 的 line-JSON 后端（方案 §4.3 子进程协议）。

stdin  每行: {"op":"infer","model":"advice-270m","variant":"full|fast","input":{...}}
stdout 每行: {"ok":true,"text":"...","confidence":0.8} 或 {"ok":false,"reason":"..."}

实现：调用同目录 llama/llama-cli 单次推理（无常驻 server，Pi 3B 上约 2-5 s）。
模型目录由 ORPI_ADVICE_TEXT_DIR 指定，默认 share/orange-pi-terminal/models/advice。
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

MAX_CHARS = 40
HERE = Path(__file__).resolve().parent
LLAMA = os.environ.get("LLAMA_CLI") or str(HERE / "llama" / "llama-cli")
MODEL_DIR = os.environ.get("ORPI_ADVICE_TEXT_DIR") or str(
    HERE.parent.parent / "share" / "orange-pi-terminal" / "models" / "advice-270m")

PROMPT_HEAD = (
    "<start_of_turn>user\n"
    "你是终端建议文案生成器。根据 JSON 特征写一句不超过40字的中文建议，"
    "不要诊断、不要提药物剂量，只输出这句话。\n"
)


def model_path(variant: str) -> str:
    name = "advice-270m-pruned-q4_0.gguf" if variant == "fast" else "advice-270m-q4_0.gguf"
    preferred = Path(MODEL_DIR) / name
    if preferred.exists():
        return str(preferred)
    for candidate in sorted(Path(MODEL_DIR).glob("*.gguf")):
        return str(candidate)
    return ""


def infer(request: dict) -> dict:
    obj = request.get("input") or {}
    variant = request.get("variant") or "full"
    path = model_path(variant)
    if not path:
        return {"ok": False, "reason": "model_missing"}
    prompt = (PROMPT_HEAD
              + json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
              + "<end_of_turn>\n<start_of_turn>model\n")
    # llama-cli 的 libggml*/libllama* 与它同目录（libexec/.../llama），
    # 没有 RPATH，必须显式给 LD_LIBRARY_PATH，否则 dlopen 失败。
    llama_dir = str(HERE / "llama")
    env = os.environ.copy()
    env["LD_LIBRARY_PATH"] = llama_dir + (
        ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
    try:
        result = subprocess.run(
            [LLAMA, "-m", path, "-p", prompt, "-n", "48", "--temp", "0",
             "-st", "--no-warmup", "--no-display-prompt", "-t", "4"],
            capture_output=True, text=True, timeout=45, env=env,
            stdin=subprocess.DEVNULL)
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "reason": f"{type(exc).__name__}: {exc}"[:200]}
    # llama-cli 的 stdout 混有 \r 进度、"> " 提示符与 [ Prompt: x t/s ] 性能行，
    # 只取最后一段真正的生成文本。
    text = ""
    for line in (result.stdout or "").replace("\r", "\n").splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith(("[", ">", "Exiting", "Loading", "llama_", "print_info")):
            continue
        if "t/s" in line or "n_predict" in line or "stop" in line.lower():
            continue
        text = line
    if not text:
        return {"ok": False, "reason": "empty"}
    return {"ok": True, "text": text[:MAX_CHARS], "confidence": 0.8}


def main() -> int:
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
            print(json.dumps({"ok": False, "reason": "unsupported"}), flush=True)
            continue
        print(json.dumps(infer(request), ensure_ascii=False), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

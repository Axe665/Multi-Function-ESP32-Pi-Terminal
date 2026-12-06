#!/usr/bin/env python3
"""advice-270m 的 line-JSON 后端（方案 §4.3 子进程协议）。

stdin  每行: {"op":"infer","model":"advice-270m","variant":"full|fast","input":{...}}
stdout 每行: {"ok":true,"text":"...","logprob":-0.42,"verified":true} 或
             {"ok":true,"text":"...","logprob":null,"verified":false} 或
             {"ok":false,"reason":"..."}

方案 §4.3「模型 logprob 低于阈值 → 一律回规则模板」：
  · 拿不到 token 平均 logprob 时**不猜置信度**，显式返回 logprob=null 且
    verified=false，由宿主按「校验不通过」回退规则模板；
  · 不自报 confidence（置信度只由规则/ONNX 判定给出，模型只写文案）；
  · 不截断 text —— 超 40 字由宿主 validate() 判 too_long 后回模板，
    静默截断会让「校验」形同虚设，还会把半句话发给用户。

后端选择（按可用性自动降级，不改协议）：
  1. llama-server 常驻（同目录 llama/llama-server，或 LLAMA_SERVER 指定）：
    一次启动、多次推理，返回 token 平均 logprob，verified=true；
  2. llama-cli 单次推理（无常驻）：能出文案但拿不到 logprob，返回
     logprob=null / verified=false，宿主据此回退规则模板。

模型目录由 ORPI_ADVICE_TEXT_DIR 指定，默认 share/orange-pi-terminal/models/advice。
"""
from __future__ import annotations

import json
import math
import os
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
LLAMA = os.environ.get("LLAMA_CLI") or str(HERE / "llama" / "llama-cli")
SERVER = os.environ.get("LLAMA_SERVER") or str(HERE / "llama" / "llama-server")
# 端口不再写死：宿主侧 15 s 超时会整组杀掉本进程，残留的 llama-server 若
# 还占着固定端口，下一次拉起就永远就绪不了（文案生成永久降级）。
# 先按配置值尝试，被占用则向后探测一个空闲端口。
SERVER_PORT = int(os.environ.get("ORPI_ADVICE_SERVER_PORT", "18088"))
# /completion 的 HTTP 超时必须短于宿主的读超时（AdviceTextWriter 15 s），
# 否则宿主先超时、本进程还在等，layered timeout 只会放大问题。
# 单次 HTTP 推理的兜底超时。宿主每次请求会带 budget_ms，infer_server 会按它
# 收紧（预算 - 2 s），这里的值只在没带预算时使用。
# 原值 10 s 低于实测推理耗时（prompt 8.9 s + 生成 2.6 s ≈ 11.5 s），
# 等于每次都在客户端先超时，宿主看到的永远是 response timeout。
HTTP_TIMEOUT = float(os.environ.get("ORPI_ADVICE_HTTP_TIMEOUT", "30"))
HEALTH_TIMEOUT_S = 40
MODEL_DIR = os.environ.get("ORPI_ADVICE_TEXT_DIR") or str(
    HERE.parent.parent / "share" / "orange-pi-terminal" / "models" / "advice-270m")

# 提示词按「跟人说话」写。原来写的是「终端建议文案生成器」，模型于是照抄
# 数据字段（「近10分钟工作电流均值132.4%，状态正常。」），读起来像报表不像提醒。
# 约束不变：≤40 字、不复述数字（宿主会校验数字必须来自输入）、不诊断、不提药量。
PROMPT_HEAD = (
    "<start_of_turn>user\n"
    "你是这台健康终端的助手，正在跟使用者本人说话。根据下面的数据，"
    "用一句不超过40字的中文口语提醒他：像同事随口说一句那样自然，"
    "不要复述具体数字，不要用「指标」「基线」「数值」「均值」这类词，"
    "不要诊断，也不要提药量。只输出这句话。\n"
)

_server: subprocess.Popen | None = None
_server_model: str | None = None
_server_port: int = 0


def port_is_free(port: int) -> bool:
    """探测 127.0.0.1:port 是否可绑定；已被占用说明有残留 server。"""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            probe.bind(("127.0.0.1", port))
        except OSError:
            return False
    return True


def pick_port(preferred: int, attempts: int = 16) -> int:
    for offset in range(attempts):
        candidate = preferred + offset
        if port_is_free(candidate):
            return candidate
    return 0


def stop_server() -> None:
    """终止常驻 llama-server 并清空全局状态。幂等。"""
    global _server, _server_model, _server_port
    if _server is None:
        _server_model = None
        _server_port = 0
        return
    if _server.poll() is None:
        _server.terminate()
        try:
            _server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            _server.kill()
            try:
                _server.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pass
    _server = None
    _server_model = None
    _server_port = 0


def model_path(variant: str) -> str:
    name = "advice-270m-pruned-q4_0.gguf" if variant == "fast" else "advice-270m-q4_0.gguf"
    preferred = Path(MODEL_DIR) / name
    if preferred.exists():
        return str(preferred)
    for candidate in sorted(Path(MODEL_DIR).glob("*.gguf")):
        return str(candidate)
    return ""


def build_prompt(obj: dict) -> str:
    return (PROMPT_HEAD
            + json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
            + "<end_of_turn>\n<start_of_turn>model\n")


def server_available() -> bool:
    return os.access(SERVER, os.X_OK)


def start_server(model: str) -> bool:
    """启动常驻 llama-server；已有同模型实例直接复用。"""
    global _server, _server_model, _server_port
    if _server is not None and _server.poll() is None and _server_model == model:
        return True
    # 旧实例：走统一清理（terminate → wait → kill），不再只 terminate 就往下走。
    stop_server()
    port = pick_port(SERVER_PORT)
    if port == 0:
        return False
    llama_dir = str(HERE / "llama")
    env = os.environ.copy()
    env["LD_LIBRARY_PATH"] = llama_dir + (
        ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
    try:
        # 注意：这里**不**用 start_new_session。宿主侧用 setsid 把本进程起成
        # 进程组首领，超时时按 pgid 整组清理；llama-server 必须留在这个组里
        # 才能被一起杀掉。若这里再开新会话，它就成了宿主 killpg 的漏网之鱼。
        # --fit off：llama.cpp 新版的「内存自适应」在 Pi 3B 上会误判可用内存，
        # 直接 abort（common_fit_params: was unable to fit model into system memory）。
        # 实测 270M 加了这个开关后能正常加载并跑到 10 t/s；不加则任何模型都可能起不来。
        # -c 512：PROMPT_HEAD 约 140 字 + JSON 约 120 字符 + 输出 40 字，合计 350+ token，
        # 降到 256 会截断 prompt，所以保持 512。
        _server = subprocess.Popen(
            [SERVER, "-m", model, "--port", str(port), "-t", "4",
             "-c", "512", "--no-webui", "--fit", "off"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env,
            stdin=subprocess.DEVNULL)
    except Exception:  # noqa: BLE001
        _server = None
        return False
    _server_port = port
    # 等 /health 就绪（Pi 3B 加载 81 MB 模型约 2-4 s）。
    deadline = time.time() + HEALTH_TIMEOUT_S
    while time.time() < deadline:
        if _server.poll() is not None:
            # 进程自己退出（缺库/端口冲突/OOM）：必须清干净再返回，
            # 否则下次会复用一个已经死掉的 Popen 句柄。
            stop_server()
            return False
        try:
            with urllib.request.urlopen(
                    f"http://127.0.0.1:{port}/health", timeout=2) as response:
                if response.status == 200:
                    _server_model = model
                    return True
        except (urllib.error.URLError, OSError):
            time.sleep(0.5)
    # 健康检查超时：不清进程会留下一个占着端口的僵尸 server，后续永远起不来。
    stop_server()
    return False


def infer_server(request: dict) -> dict:
    obj = request.get("input") or {}
    variant = request.get("variant") or "full"
    path = model_path(variant)
    if not path:
        return {"ok": False, "reason": "model_missing"}
    if not start_server(path):
        return {"ok": False, "reason": "server_unavailable"}
    payload = json.dumps({
        "prompt": build_prompt(obj),
        "n_predict": 48,
        "temperature": 0,
        "logprobs": 1,
        "stop": ["<end_of_turn>"],
        # system prompt 是固定前缀，只有 JSON 数据在变：缓存能省掉大部分
        # prompt 处理时间（Pi 上实测 prompt 处理 8.9 s，是单次耗时的大头）。
        "cache_prompt": True,
    }).encode()
    # 宿主的读超时是这条链路的硬上限：这里必须比它短，否则宿主先超时、
    # 本进程还在等，layered timeout 只会把问题放大。
    budget = request.get("budget_ms")
    timeout_s = HTTP_TIMEOUT
    if isinstance(budget, (int, float)) and budget > 0:
        timeout_s = max(5.0, min(HTTP_TIMEOUT, float(budget) / 1000.0 - 2.0))
    try:
        req = urllib.request.Request(
            f"http://127.0.0.1:{_server_port}/completion", data=payload,
            headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=timeout_s) as response:
            body = json.loads(response.read().decode("utf-8"))
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "reason": f"{type(exc).__name__}: {exc}"[:200]}
    text = (body.get("content") or "").strip()
    if not text:
        return {"ok": False, "reason": "empty"}
    # 方案 §4.3：token 平均 logprob（取每个位置最高概率的 log 值）。
    tokens = body.get("completion_probabilities") or []
    logprobs: list[float] = []
    for token in tokens:
        # 两种返回格式都要认，否则升引擎会静默降级：
        #   旧版：{"probs": [{ "prob": 0.93, ... }]}  —— 概率，需要取 log
        #   新版（llama.cpp 1.0+）：{"token": ..., "logprob": -0.07, "top_logprobs": [...]}
        #      —— 已经是 log 概率，直接用
        # 只认旧格式时新版会一 token 都取不到 → logprob=null → verified=false →
        # 宿主按「校验不通过」回退规则模板，模型写了字却等于没写。
        if "logprob" in token:
            try:
                value = float(token["logprob"])
            except (TypeError, ValueError):
                continue
            if math.isfinite(value):
                logprobs.append(value)
            continue
        probs = token.get("probs") or []
        if not probs:
            continue
        best = probs[0]
        try:
            probability = float(best.get("prob", 0.0))
        except (TypeError, ValueError):
            continue
        if probability > 0:
            logprobs.append(math.log(probability))
    result = {"ok": True, "text": text}   # 原文返回，长度校验留给宿主（§4.3 超 40 字回模板）
    if logprobs:
        result["logprob"] = sum(logprobs) / len(logprobs)
        result["verified"] = True
    else:
        # 后端没给 token 概率：明确返回 null + verified=false，让宿主按
        # 「校验不通过」回退规则模板，而不是拿一个编出来的 0.8 蒙混过关。
        result["logprob"] = None
        result["verified"] = False
    return result


def infer_cli(request: dict) -> dict:
    obj = request.get("input") or {}
    variant = request.get("variant") or "full"
    path = model_path(variant)
    if not path:
        return {"ok": False, "reason": "model_missing"}
    prompt = build_prompt(obj)
    # llama-cli 的 libggml*/libllama* 与它同目录（libexec/.../llama），
    # 没有 RPATH，必须显式给 LD_LIBRARY_PATH，否则 dlopen 失败。
    llama_dir = str(HERE / "llama")
    env = os.environ.copy()
    env["LD_LIBRARY_PATH"] = llama_dir + (
        ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
    try:
        result = subprocess.run(
            [LLAMA, "-m", path, "-p", prompt, "-n", "48", "--temp", "0",
             "-st", "--no-warmup", "--no-display-prompt", "-t", "2"],
            capture_output=True, text=True, timeout=120, env=env,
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
    return {"ok": True, "text": text, "logprob": None, "verified": False}


def infer(request: dict) -> dict:
    if server_available():
        result = infer_server(request)
        # server 起不来（缺库/端口占用）时退回单次推理，不影响主链路。
        if result.get("ok"):
            return result
        if result.get("reason") not in ("server_unavailable", "model_missing"):
            return result
    return infer_cli(request)


def main() -> int:
    try:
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
            print(json.dumps(infer(request), ensure_ascii=False), flush=True)
    finally:
        # 除 SIGKILL 以外的一切退出路径都必须带走 llama-server：
        # SIGTERM 由下面的 handler 转成正常退出，本 finally 才跑得到。
        stop_server()
    return 0


def _on_terminate(signum, _frame) -> None:
    """把 SIGTERM/SIGINT 转成正常退出，让 main() 的 finally 清理子进程。"""
    raise SystemExit(0)


if __name__ == "__main__":
    # 宿主 stop/shutdown 发 SIGTERM：默认处置会直接杀进程，finally 不执行，
    # llama-server 就成了孤儿并占住端口。装 handler 先走正常退出。
    signal.signal(signal.SIGTERM, _on_terminate)
    signal.signal(signal.SIGINT, _on_terminate)
    sys.exit(main())

"""Remote access clients for the acceptance toolchain.

Design notes:
* SSH uses the operator's normal ssh configuration/keys and never prompts.
* HTTP clients avoid environment proxies so lab `.local` addresses are reached
  directly.
* Secrets are read from environment variables by name; they are never written
  to evidence or logs.
"""
from __future__ import annotations

import base64
import hashlib
import hmac
import json
import os
import shlex
import ssl
import struct
import subprocess
import time
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any


class RemoteError(RuntimeError):
    pass


# ---------------------------------------------------------------- SSH / Pi


class SSHClient:
    def __init__(self, target: str, port: int = 22, extra_args: list[str] | None = None, timeout: int = 10):
        self.target = target
        self.port = int(port)
        self.extra_args = list(extra_args or [])
        self.timeout = int(timeout)

    def run(self, command: str, input_bytes: bytes | None = None, timeout: float | None = None) -> subprocess.CompletedProcess[bytes]:
        args = [
            "ssh",
            "-T",
            "-o",
            "BatchMode=yes",
            "-o",
            "StrictHostKeyChecking=accept-new",
            "-o",
            f"ConnectTimeout={self.timeout}",
            "-o",
            "LogLevel=ERROR",
            *self.extra_args,
            "-p",
            str(self.port),
            self.target,
            command,
        ]
        try:
            return subprocess.run(
                args,
                input=input_bytes,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=timeout or 30,
            )
        except subprocess.TimeoutExpired as exc:
            raise RemoteError(f"SSH 命令超时：{command[:80]}") from exc
        except OSError as exc:
            raise RemoteError(f"无法启动 ssh：{exc}") from exc


class PiClient:
    def __init__(self, cfg: Any):
        self.cfg = cfg
        self.ssh = SSHClient(
            str(cfg.require("pi.ssh")),
            int(cfg.get("pi.ssh_port", cfg.get("pi.port", 22))),
            list(cfg.get("pi.ssh_extra_args", []) or []),
            int(cfg.get("acceptance.ssh_timeout_sec", 10)),
        )
        self.socket = str(cfg.require("pi.socket"))
        self.state_dir = str(cfg.require("pi.state_dir"))
        self.helper_path = str(cfg.get("pi.helper_path", "/tmp/orpi_acceptance_helper.py"))
        self._helper_ready = False

    def run(self, command: str, timeout: float = 30, input_bytes: bytes | None = None):
        return self.ssh.run(command, input_bytes=input_bytes, timeout=timeout)

    def ensure_helper(self) -> None:
        if self._helper_ready:
            return
        source = Path(__file__).with_name("remote_agent.py").read_bytes()
        command = f"cat > {shlex.quote(self.helper_path)}"
        result = self.run(command, timeout=20, input_bytes=source)
        if result.returncode != 0:
            raise RemoteError(f"上传远程助手失败：{result.stderr.decode('utf-8', 'replace').strip()[:400]}")
        self._helper_ready = True

    def call_helper(self, op: str, **params: Any) -> dict[str, Any]:
        self.ensure_helper()
        payload = {
            "op": op,
            "socket": self.socket,
            "state_dir": self.state_dir,
            **params,
        }
        encoded = base64.b64encode(json.dumps(payload, ensure_ascii=False).encode("utf-8")).decode("ascii")
        command = f"python3 {shlex.quote(self.helper_path)} {shlex.quote(encoded)}"
        result = self.run(command, timeout=float(params.get("_ssh_timeout", 40)))
        if result.returncode != 0:
            raise RemoteError(
                f"远程助手执行失败（{op}）：{result.stderr.decode('utf-8', 'replace').strip()[:400]}"
            )
        text = result.stdout.decode("utf-8", "replace").strip()
        if not text:
            raise RemoteError(f"远程助手无输出（{op}）")
        try:
            parsed = json.loads(text.splitlines()[-1])
        except json.JSONDecodeError as exc:
            raise RemoteError(f"远程助手输出不是 JSON（{op}）：{text[:300]}") from exc
        error = (parsed.get("error") or {}) if isinstance(parsed, dict) else {}
        if error.get("code") == "HELPER_ERROR":
            raise RemoteError(f"远程助手错误（{op}）：{error.get('message', '')}")
        return parsed

    def health(self) -> dict[str, Any]:
        return self.call_helper("health")

    def features(self, uid: str, module: int, window_ms: int) -> dict[str, Any]:
        return self.call_helper("features", uid=uid, module=module, window_ms=window_ms)

    def inject(
        self,
        *,
        uids: list[str],
        module: int,
        record: str,
        instance: str,
        values: dict[str, Any],
        count: int = 1,
        spacing_ms: int = 0,
    ) -> dict[str, Any]:
        return self.call_helper(
            "inject",
            uids=uids,
            module=module,
            record=record,
            instance=instance,
            values=values,
            count=count,
            spacing_ms=spacing_ms,
            _ssh_timeout=60,
        )

    def advice(
        self,
        *,
        uid: str,
        module: int,
        window_ms: int,
        timeout_ms: int,
        rewrite: bool,
    ) -> dict[str, Any]:
        return self.call_helper(
            "advice",
            uid=uid,
            module=module,
            window_ms=window_ms,
            timeout_ms=timeout_ms,
            rewrite=rewrite,
            _ssh_timeout=max(30.0, timeout_ms / 1000.0 + 35.0),
        )

    def night(
        self,
        *,
        uid: str,
        enabled: bool,
        start_min: int,
        end_min: int,
        user_ids: list[str],
    ) -> dict[str, Any]:
        return self.call_helper(
            "night",
            uid=uid,
            enabled=enabled,
            start_min=start_min,
            end_min=end_min,
            users=max(1, len(user_ids)),
            user_ids=user_ids,
        )

    def report_now(self, *, uid: str, reason: str = "manual") -> dict[str, Any]:
        return self.call_helper("report", uid=uid, reason=reason, _ssh_timeout=60)

    def daemon_logs(self) -> str:
        command = str(self.cfg.get("pi.daemon_log_command", "journalctl --user -u mt-hypervisor -n 1500 --no-pager"))
        return self._log_command(command)

    def gui_logs(self) -> str:
        command = str(self.cfg.get("pi.gui_log_command", "journalctl --user -u pi-module-terminal -n 1500 --no-pager"))
        return self._log_command(command)

    def _log_command(self, command: str) -> str:
        if not command.strip():
            return ""
        result = self.run(command, timeout=30)
        if result.returncode != 0:
            raise RemoteError(f"读取日志失败：{result.stderr.decode('utf-8', 'replace').strip()[:300]}")
        return result.stdout.decode("utf-8", "replace")

    def services(self, names: list[str]) -> dict[str, str]:
        command = "systemctl --user is-active " + " ".join(shlex.quote(n) for n in names)
        result = self.run(command, timeout=15)
        lines = result.stdout.decode("utf-8", "replace").splitlines()
        return {name: (lines[i].strip() if i < len(lines) else "") for i, name in enumerate(names)}

    def sudo_available(self) -> bool:
        result = self.run("sudo -n true", timeout=10)
        return result.returncode == 0

    def now_epoch(self) -> int:
        result = self.run("date +%s", timeout=10)
        if result.returncode != 0:
            raise RemoteError(f"读取 Pi 时间失败：{result.stderr.decode('utf-8', 'replace')[:200]}")
        return int(result.stdout.decode("utf-8", "replace").strip())

    def local_time_of_day_minutes(self) -> int:
        result = self.run("date +%H%M", timeout=10)
        if result.returncode != 0:
            raise RemoteError("读取 Pi 的本地时间失败")
        raw = result.stdout.decode("utf-8", "replace").strip()
        if len(raw) != 4 or not raw.isdigit():
            raise RemoteError(f"Pi 时间输出异常：{raw!r}")
        return int(raw[:2]) * 60 + int(raw[2:])

    def local_datetime(self) -> str:
        result = self.run("date '+%Y-%m-%d %H:%M:%S %Z %z'", timeout=10)
        return result.stdout.decode("utf-8", "replace").strip()

    def target_epoch_today_or_tomorrow(self, simulate_at: str) -> int:
        if not simulate_at or len(simulate_at.split(":")) != 2:
            raise RemoteError("night.simulate_at 必须是 HH:MM")
        hh, mm = simulate_at.split(":")
        try:
            int(hh)
            int(mm)
        except ValueError as exc:
            raise RemoteError("night.simulate_at 必须是 HH:MM") from exc
        command = (
            "now=$(date +%s); "
            f"target=$(date -d 'today {hh}:{mm}' +%s); "
            f"if [ \"$target\" -le \"$now\" ]; then target=$(date -d 'tomorrow {hh}:{mm}' +%s); fi; "
            "echo \"$target\""
        )
        result = self.run(command, timeout=10)
        if result.returncode != 0:
            raise RemoteError(f"计算模拟时间失败：{result.stderr.decode('utf-8', 'replace')[:200]}")
        return int(result.stdout.decode("utf-8", "replace").strip())

    def set_epoch(self, epoch: int) -> None:
        result = self.run(f"sudo -n date -s @{int(epoch)}", timeout=15)
        if result.returncode != 0:
            raise RemoteError(f"设置 Pi 时间失败：{result.stderr.decode('utf-8', 'replace').strip()[:300]}")

    def read_remote_file(self, path: str) -> bytes | None:
        quoted = shlex.quote(path)
        command = f"if [ -e {quoted} ]; then cat -- {quoted}; else exit 44; fi"
        result = self.run(command, timeout=20)
        if result.returncode == 44:
            return None
        if result.returncode != 0:
            raise RemoteError(f"读取 Pi 文件失败（{path}）：{result.stderr.decode('utf-8', 'replace')[:200]}")
        return result.stdout

    def write_remote_file(self, path: str, data: bytes) -> None:
        quoted = shlex.quote(path)
        result = self.run(f"cat > {quoted}", input_bytes=data, timeout=20)
        if result.returncode != 0:
            raise RemoteError(f"写入 Pi 文件失败（{path}）：{result.stderr.decode('utf-8', 'replace')[:200]}")


# ---------------------------------------------------------------- HTTP


@dataclass
class HttpResponse:
    status: int
    text: str
    data: Any = None
    headers: dict[str, str] | None = None

    @property
    def ok(self) -> bool:
        return 200 <= self.status < 300

    def as_dict(self) -> dict[str, Any]:
        return {"status": self.status, "data": self.data, "text": self.text[:4000]}


class HttpClient:
    def __init__(self, base_url: str, timeout: float = 20, verify_tls: bool = True, ca_file: str = ""):
        self.base_url = base_url.rstrip("/")
        self.timeout = timeout
        self.verify_tls = verify_tls
        context = None
        if base_url.startswith("https://"):
            if not verify_tls:
                context = ssl._create_unverified_context()
            elif ca_file:
                context = ssl.create_default_context(cafile=ca_file)
        handlers: list[Any] = [urllib.request.ProxyHandler({})]
        handlers.append(urllib.request.HTTPCookieProcessor())
        if context is not None:
            handlers.append(urllib.request.HTTPSHandler(context=context))
        self.opener = urllib.request.build_opener(*handlers)

    def request(
        self,
        method: str,
        path: str,
        *,
        body: dict[str, Any] | None = None,
        headers: dict[str, str] | None = None,
        timeout: float | None = None,
    ) -> HttpResponse:
        url = path if path.startswith("http://") or path.startswith("https://") else self.base_url + (path if path.startswith("/") else "/" + path)
        data = None
        hdrs = {"Accept": "application/json"}
        if body is not None:
            data = json.dumps(body, ensure_ascii=False).encode("utf-8")
            hdrs["Content-Type"] = "application/json"
        if headers:
            hdrs.update(headers)
        request = urllib.request.Request(url, data=data, headers=hdrs, method=method.upper())
        try:
            with self.opener.open(request, timeout=timeout or self.timeout) as response:
                raw = response.read().decode("utf-8", "replace")
                return self._response(response.status, raw, dict(response.headers))
        except urllib.error.HTTPError as exc:
            raw = exc.read().decode("utf-8", "replace")
            return self._response(exc.code, raw, dict(exc.headers))
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            raise RemoteError(f"HTTP 请求失败：{method.upper()} {url}：{exc}") from exc

    @staticmethod
    def _response(status: int, raw: str, headers: dict[str, str]) -> HttpResponse:
        parsed: Any = None
        if raw:
            try:
                parsed = json.loads(raw)
            except json.JSONDecodeError:
                parsed = None
        return HttpResponse(status=status, text=raw, data=parsed, headers=headers)

    def get(self, path: str, *, headers: dict[str, str] | None = None, timeout: float | None = None) -> HttpResponse:
        return self.request("GET", path, headers=headers, timeout=timeout)

    def post(self, path: str, *, body: dict[str, Any] | None = None, headers: dict[str, str] | None = None, timeout: float | None = None) -> HttpResponse:
        return self.request("POST", path, body=body, headers=headers, timeout=timeout)


class EdgeClient:
    def __init__(self, cfg: Any):
        self.cfg = cfg
        self.base_url = str(cfg.require("edge.base_url")).rstrip("/")
        token_env = str(cfg.get("edge.admin_token_env", "") or "")
        self.token = os.environ.get(token_env, "") if token_env else ""
        self.http = HttpClient(self.base_url, float(cfg.get("edge.http_timeout_sec", cfg.get("acceptance.http_timeout_sec", 20))))

    def headers(self) -> dict[str, str]:
        if not self.token:
            return {}
        # 当前边源码使用 Authorization: Bearer；旧版边曾使用 X-Admin-Token。
        # 同时发送两种头，兼容不同部署快照。
        return {"Authorization": f"Bearer {self.token}", "X-Admin-Token": self.token}

    def health(self) -> HttpResponse:
        return self.http.get("/api/v1/health", headers=self.headers())

    def devices(self) -> HttpResponse:
        return self.http.get("/api/v1/devices", headers=self.headers())

    def overview(self) -> HttpResponse:
        return self.http.get("/api/v1/overview", headers=self.headers())

    def settings(self) -> HttpResponse:
        return self.http.get("/api/v1/settings", headers=self.headers())

    def batches(self, device: str | None = None, limit: int = 100) -> HttpResponse:
        query = {"limit": str(limit)}
        if device:
            query["device"] = device
        return self.http.get("/api/v1/batches?" + urllib.parse.urlencode(query), headers=self.headers())

    def series(self, device: str, metric: str, hours: int = 24) -> HttpResponse:
        query = urllib.parse.urlencode({"metric": metric, "hours": str(hours)})
        path = f"/api/v1/devices/{urllib.parse.quote(device, safe='')}/series?{query}"
        return self.http.get(path, headers=self.headers())

    def push_cloud(self) -> HttpResponse:
        timeout = float(self.cfg.get("acceptance.cloud_report_timeout_sec", 180))
        return self.http.post("/api/v1/report/cloud", headers=self.headers(), timeout=timeout)


def totp_code(secret: str, at: float | None = None, step: int = 30, digits: int = 6) -> str:
    """RFC 6238 TOTP compatible with cloud/auth.py."""
    raw = secret.strip().replace(" ", "").upper()
    key = base64.b32decode(raw + "=" * ((8 - len(raw) % 8) % 8))
    counter = int((time.time() if at is None else at) // step)
    digest = hmac.new(key, struct.pack(">Q", counter), hashlib.sha1).digest()
    offset = digest[-1] & 0x0F
    code = struct.unpack(">I", digest[offset:offset + 4])[0] & 0x7FFFFFFF
    return str(code % (10 ** digits)).zfill(digits)


class CloudClient:
    def __init__(self, cfg: Any):
        self.cfg = cfg
        self.base_url = str(cfg.require("cloud.base_url")).rstrip("/")
        token_env = str(cfg.get("cloud.admin_token_env", "") or "")
        password_env = str(cfg.get("cloud.admin_password_env", "") or "")
        totp_env = str(cfg.get("cloud.admin_totp_env", "") or "")
        self.token = os.environ.get(token_env, "") if token_env else ""
        self.password = os.environ.get(password_env, "") if password_env else ""
        self.totp_secret = os.environ.get(totp_env, "") if totp_env else ""
        self.http = HttpClient(
            self.base_url,
            float(cfg.get("cloud.http_timeout_sec", cfg.get("acceptance.http_timeout_sec", 20))),
            bool(cfg.get("cloud.verify_tls", True)),
            str(cfg.get("cloud.ca_file", "") or ""),
        )
        self._admin_ready = False

    def health(self) -> HttpResponse:
        return self.http.get("/api/v1/health")

    def admin_headers(self) -> dict[str, str]:
        return {"Authorization": f"Bearer {self.token}"} if self.token else {}

    def _ensure_admin(self) -> None:
        if self._admin_ready:
            return
        if self.token:
            self._admin_ready = True
            return
        health = self.health()
        if health.ok and isinstance(health.data, dict) and not health.data.get("auth_required", True):
            self._admin_ready = True
            return
        if not (self.password and self.totp_secret):
            raise RemoteError(
                "云端需要管理员认证，但未提供凭据。请设置配置中的 admin_password_env 与 admin_totp_env，"
                "或提供 admin_token_env。"
            )
        code = totp_code(self.totp_secret)
        login = self.http.post("/api/v1/auth/login", body={"password": self.password, "code": code})
        if not login.ok or not isinstance(login.data, dict) or not login.data.get("ok"):
            raise RemoteError("云端管理员登录失败；请检查口令、TOTP 密钥及云主机时间")
        self._admin_ready = True

    def admin_get(self, path: str, *, timeout: float | None = None) -> HttpResponse:
        self._ensure_admin()
        return self.http.get(path, headers=self.admin_headers(), timeout=timeout)

    def admin_post(self, path: str, *, body: dict[str, Any] | None = None, timeout: float | None = None) -> HttpResponse:
        self._ensure_admin()
        return self.http.post(path, body=body, headers=self.admin_headers(), timeout=timeout)

    def overview(self) -> HttpResponse:
        return self.admin_get("/api/v1/overview")

    def devices(self) -> HttpResponse:
        return self.admin_get("/api/v1/devices")

    def reports(self, limit: int = 20) -> HttpResponse:
        query = urllib.parse.urlencode({"limit": str(limit)})
        return self.admin_get(f"/api/v1/ai/reports?{query}")

    def create_report(self, body: dict[str, Any]) -> HttpResponse:
        timeout = float(self.cfg.get("acceptance.cloud_report_timeout_sec", 180))
        return self.admin_post("/api/v1/ai/reports", body=body, timeout=timeout)

    def privacy_audit(self) -> HttpResponse:
        return self.admin_get("/api/v1/privacy/audit")

    def admin_configured(self) -> bool:
        if self.token:
            return True
        if self.password and self.totp_secret:
            return True
        return False

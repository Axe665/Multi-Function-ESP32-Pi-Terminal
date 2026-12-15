"""Configuration loading and validation for the acceptance toolchain."""
from __future__ import annotations

import os
import re
from pathlib import Path
from typing import Any

try:
    import tomllib
except ModuleNotFoundError as exc:  # pragma: no cover - Python < 3.11
    raise SystemExit("Python 3.11+ is required (tomllib missing)") from exc


class ConfigError(ValueError):
    pass


_ENV_PATTERN = re.compile(r"\$\{([A-Za-z_][A-Za-z0-9_]*)\}")


def load_env_file(path: str | Path) -> None:
    """Load a small KEY=VALUE file into os.environ.

    Values already present in the environment win; the file is meant for
    demo/lab secrets such as cloud admin password and TOTP secret.
    """
    env_path = Path(path).expanduser()
    for raw in env_path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("export "):
            line = line[7:].lstrip()
        key, sep, value = line.partition("=")
        key = key.strip()
        if not sep or not key or not re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", key):
            continue
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in ("'", '"'):
            value = value[1:-1]
        os.environ.setdefault(key, value)


def _expand(value: Any) -> Any:
    if isinstance(value, str):
        return _ENV_PATTERN.sub(lambda m: os.environ.get(m.group(1), m.group(0)), value)
    if isinstance(value, list):
        return [_expand(v) for v in value]
    if isinstance(value, dict):
        return {k: _expand(v) for k, v in value.items()}
    return value


def _redact(value: Any) -> Any:
    if isinstance(value, dict):
        out: dict[str, Any] = {}
        for k, v in value.items():
            low = str(k).lower()
            if any(word in low for word in ("token", "password", "secret", "totp")) and not low.endswith("_env"):
                out[k] = "<redacted>"
            else:
                out[k] = _redact(v)
        return out
    if isinstance(value, list):
        return [_redact(v) for v in value]
    return value


class Config:
    def __init__(self, raw: dict[str, Any], path: Path):
        self.raw = raw
        self.path = path
        self.base_dir = path.parent

    def get(self, dotted: str, default: Any = None) -> Any:
        node: Any = self.raw
        for part in dotted.split("."):
            if not isinstance(node, dict) or part not in node:
                return default
            node = node[part]
        return node

    def require(self, dotted: str) -> Any:
        value = self.get(dotted)
        if value is None or value == "" or value == []:
            raise ConfigError(f"缺少配置项：{dotted}")
        return value

    @property
    def run_root(self) -> Path:
        value = self.get("acceptance.run_root", "runs")
        path = Path(str(value)).expanduser()
        return path if path.is_absolute() else (self.base_dir / path).resolve()

    @property
    def default_suites(self) -> list[str]:
        value = self.get("acceptance.default_suites")
        return [str(v) for v in value] if isinstance(value, list) else []

    @property
    def allowed_known_gaps(self) -> set[str]:
        value = self.get("known_gaps.allow", [])
        if isinstance(value, list):
            return {str(v) for v in value}
        return set()

    def sanitized(self) -> dict[str, Any]:
        return _redact(self.raw)

    def validate(self) -> None:
        required = [
            "pi.ssh",
            "pi.socket",
            "pi.state_dir",
            "pi.test_uid",
            "payloads.planter.record",
            "payloads.planter.instance",
            "payloads.planter.values",
            "payloads.guardrail.record",
            "payloads.guardrail.instance",
            "payloads.guardrail.values",
            "edge.base_url",
            "night.participants",
        ]
        missing = [k for k in required if self.get(k) in (None, "", [])]
        if missing:
            raise ConfigError("缺少配置项：" + "、".join(missing))
        if not isinstance(self.get("night.participants"), list):
            raise ConfigError("night.participants 必须是数组")
        if not isinstance(self.get("pi.expected_modules", []), list):
            raise ConfigError("pi.expected_modules 必须是数组")
        if self.get("night.start_min", 1380) == self.get("night.end_min", 420):
            raise ConfigError("night.start_min 与 night.end_min 不能相同")


def load_config(path: str | Path, env_file: str | Path | None = None) -> Config:
    config_path = Path(path).expanduser().resolve()
    if env_file:
        load_env_file(env_file)
    try:
        raw = tomllib.loads(config_path.read_text(encoding="utf-8"))
    except FileNotFoundError as exc:
        raise ConfigError(f"配置文件不存在：{config_path}") from exc
    except tomllib.TOMLDecodeError as exc:
        raise ConfigError(f"配置文件格式错误：{exc}") from exc

    # Optional env_file declared in the config itself. CLI-provided values win.
    env_from_config = raw.get("acceptance", {}).get("env_file")
    if env_from_config and not env_file:
        candidate = Path(str(env_from_config)).expanduser()
        if not candidate.is_absolute():
            candidate = config_path.parent / candidate
        if candidate.exists():
            load_env_file(candidate)

    raw = _expand(raw)
    cfg = Config(raw, config_path)
    cfg.validate()
    return cfg

#!/usr/bin/env python3
"""Validate the terminal-owned orpi contracts and their examples.

This is intentionally dependency-light at runtime: only the development/test
environment needs jsonschema.  The terminal itself never imports this file.

Usage:
  python3 tools/contracts/check_contracts.py --check
  python3 tools/contracts/check_contracts.py --update-sums
  python3 tools/contracts/check_contracts.py --validate path/to/payload.json
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path
from typing import Any, Iterable

ROOT = Path(__file__).resolve().parents[2]
CONTRACTS = ROOT / "contracts"
EXAMPLE_DIR = CONTRACTS / "examples"
SUMS = CONTRACTS / "SHA256SUMS"

SCHEMAS = {
    "data-schema": "manifest/data-schema.v1.json",
    "telemetry": "wire/telemetry.v1.json",
    "advice": "wire/advice.v1.json",
    "model-request": "model/request.v1.json",
}

# Examples are named <kind>.<case>.json; the prefix selects the schema.
EXAMPLE_PREFIX = {
    "data-schema.": "data-schema",
    "telemetry.": "telemetry",
    "advice.": "advice",
    "model-request.": "model-request",
}

FORBIDDEN_L1_KEYS = {"userId", "user_id", "subject", "min", "max", "batch_id"}
UUID_RE = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$")
RECORD_RE = re.compile(r"^[a-z][a-z0-9_]*\.[a-z][a-z0-9_]*$")


def _load_json(path: Path) -> Any:
    with path.open("r", encoding="utf-8") as stream:
        return json.load(stream)


def _jsonschema_module():
    try:
        from jsonschema import Draft202012Validator  # type: ignore
    except ImportError:
        print(
            "missing dependency: jsonschema\n"
            "  python3 -m pip install -r pi_terminal/tools/requirements.txt",
            file=sys.stderr,
        )
        raise SystemExit(2)
    return Draft202012Validator


def schema_path(name: str) -> Path:
    return CONTRACTS / SCHEMAS[name]


def load_schema(name: str) -> dict[str, Any]:
    return _load_json(schema_path(name))


def _iter_forbidden(value: Any, path: str = "$") -> Iterable[str]:
    if isinstance(value, dict):
        for key, child in value.items():
            child_path = f"{path}.{key}"
            if key in FORBIDDEN_L1_KEYS:
                yield child_path
            yield from _iter_forbidden(child, child_path)
    elif isinstance(value, list):
        for index, child in enumerate(value):
            yield from _iter_forbidden(child, f"{path}[{index}]")


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _is_number(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def semantic_errors(name: str, payload: dict[str, Any]) -> list[str]:
    """Cross-field rules JSON Schema cannot express."""
    errors: list[str] = []

    if name == "data-schema":
        for record_name, record in payload.get("records", {}).items():
            prefix = record_name.split(".", 1)[0]
            kind = record.get("kind")
            if prefix != kind:
                errors.append(f"{record_name}: kind '{kind}' must match prefix '{prefix}'")
            for field_name, field in record.get("fields", {}).items():
                field_type = field.get("type")
                has_min = "min" in field
                has_max = "max" in field
                if has_min and has_max and field["min"] > field["max"]:
                    errors.append(f"{record_name}.{field_name}: min > max")
                enum_values = field.get("enum")
                if field_type == "enum" and not enum_values:
                    errors.append(f"{record_name}.{field_name}: type=enum requires enum")
                if enum_values:
                    expected = {
                        "string": str,
                        "bool": bool,
                        "int": int,
                        "double": (int, float),
                    }.get(field_type)
                    if expected:
                        for value in enum_values:
                            if field_type == "int" and isinstance(value, bool):
                                errors.append(f"{record_name}.{field_name}: enum value is bool, expected int")
                            elif not isinstance(value, expected):
                                errors.append(
                                    f"{record_name}.{field_name}: enum value {value!r} does not match {field_type}"
                                )
        return errors

    if name == "telemetry":
        window = payload.get("window", {})
        if isinstance(window.get("from"), int) and isinstance(window.get("to"), int):
            if window["to"] <= window["from"]:
                errors.append("window.to must be greater than window.from")
        sent_at = payload.get("sent_at")
        if _is_int(sent_at) and _is_int(window.get("to")) and sent_at < window["to"]:
            errors.append("sent_at must not be earlier than window.to")
        seen: set[tuple[str, int]] = set()
        for aggregate in payload.get("aggregates", []):
            key = (aggregate.get("metric"), aggregate.get("module_id"))
            if key in seen:
                errors.append(f"duplicate aggregate metric/module: {key}")
            seen.add(key)
            if _is_int(aggregate.get("k")) and _is_int(aggregate.get("n_subjects")):
                if aggregate["k"] > aggregate["n_subjects"]:
                    errors.append(f"{key}: k must not exceed n_subjects")
            if _is_int(aggregate.get("n_samples")) and _is_int(aggregate.get("n_subjects")):
                if aggregate["n_samples"] < aggregate["n_subjects"]:
                    errors.append(f"{key}: n_samples must be >= n_subjects")
        for path in _iter_forbidden(payload):
            errors.append(f"forbidden L1 key at {path}")
        return errors

    if name == "advice":
        for index, item in enumerate(payload.get("items", [])):
            confidence = item.get("confidence")
            if _is_number(confidence) and not 0 <= confidence <= 1:
                errors.append(f"items[{index}].confidence outside [0,1]")
        for path in _iter_forbidden(payload):
            errors.append(f"forbidden key at {path}")
        return errors

    if name == "model-request":
        if not UUID_RE.match(str(payload.get("request_id", ""))):
            errors.append("request_id must be a UUID")
        seen: set[str] = set()
        for metric in payload.get("metrics", []):
            name_value = metric.get("metric")
            if name_value in seen:
                errors.append(f"duplicate metric: {name_value}")
            seen.add(name_value)
        for path in _iter_forbidden(payload):
            errors.append(f"forbidden L1 key at {path}")
        return errors

    return errors


def validate_payload(name: str, payload: dict[str, Any]) -> list[str]:
    """Return human-readable errors; empty means valid."""
    if name not in SCHEMAS:
        return [f"unknown contract: {name}"]
    Validator = _jsonschema_module()
    schema = load_schema(name)
    validator = Validator(schema)
    errors: list[str] = []
    for error in sorted(validator.iter_errors(payload), key=lambda item: list(item.path)):
        location = "$" + "".join(f"[{part!r}]" for part in error.path)
        errors.append(f"{location}: {error.message}")
    errors.extend(semantic_errors(name, payload))
    return errors


def example_contract(path: Path) -> str | None:
    for prefix, name in EXAMPLE_PREFIX.items():
        if path.name.startswith(prefix):
            return name
    return None


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _sum_files() -> list[Path]:
    files = [CONTRACTS / relative for relative in SCHEMAS.values()]
    files.extend(sorted(EXAMPLE_DIR.glob("*.json")))
    return files


def update_sums() -> None:
    lines = []
    for path in _sum_files():
        lines.append(f"{_sha256(path)}  {path.relative_to(CONTRACTS).as_posix()}")
    SUMS.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote {SUMS.relative_to(ROOT)} ({len(lines)} files)")


def check_sums() -> list[str]:
    errors: list[str] = []
    if not SUMS.is_file():
        return ["contracts/SHA256SUMS missing; run --update-sums"]
    recorded: dict[str, str] = {}
    for line in SUMS.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        parts = line.split("  ", 1)
        if len(parts) != 2:
            errors.append(f"bad SHA256SUMS line: {line!r}")
            continue
        recorded[parts[1]] = parts[0]
    expected = {path.relative_to(CONTRACTS).as_posix() for path in _sum_files()}
    for relative in sorted(expected):
        if relative not in recorded:
            errors.append(f"SHA256SUMS missing entry: {relative}")
            continue
        actual = _sha256(CONTRACTS / relative)
        if actual != recorded[relative]:
            errors.append(f"SHA256SUMS mismatch: {relative}")
    for relative in sorted(set(recorded) - expected):
        errors.append(f"SHA256SUMS has stale entry: {relative}")
    return errors


VENDOR_DIRS = ["vendor/edge"]


def check_vendor() -> list[str]:
    """vendor 副本：按各目录的 SHA256SUMS 校验，防止本地偷偷改字段。"""
    errors: list[str] = []
    for relative in VENDOR_DIRS:
        directory = CONTRACTS / relative
        sums = directory / "SHA256SUMS"
        if not sums.is_file():
            errors.append(f"{relative}: SHA256SUMS missing")
            continue
        for line in sums.read_text(encoding="utf-8").splitlines():
            parts = line.split("  ", 1)
            if len(parts) != 2:
                errors.append(f"{relative}: bad SHA256SUMS line: {line!r}")
                continue
            digest, name = parts
            path = directory / name
            if not path.is_file():
                errors.append(f"{relative}: vendored file missing: {name}")
                continue
            if _sha256(path) != digest:
                errors.append(f"{relative}: vendored file drifted: {name}")
    return errors


def check_all() -> list[str]:
    errors: list[str] = []
    Validator = _jsonschema_module()

    for name, relative in SCHEMAS.items():
        path = CONTRACTS / relative
        if not path.is_file():
            errors.append(f"missing schema: {relative}")
            continue
        try:
            Validator.check_schema(_load_json(path))
        except Exception as exc:  # jsonschema raises SchemaError
            errors.append(f"{relative}: invalid JSON Schema: {exc}")

    examples = sorted(EXAMPLE_DIR.glob("*.json"))
    if not examples:
        errors.append("contracts/examples has no .json examples")
    for path in examples:
        name = example_contract(path)
        if not name:
            errors.append(f"example has no schema prefix: {path.name}")
            continue
        try:
            payload = _load_json(path)
        except json.JSONDecodeError as exc:
            errors.append(f"{path.name}: invalid JSON: {exc}")
            continue
        for error in validate_payload(name, payload):
            errors.append(f"{path.name}: {error}")

    errors.extend(check_sums())
    errors.extend(check_vendor())
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="validate schemas, examples and SHA256SUMS")
    parser.add_argument("--update-sums", action="store_true", help="rewrite contracts/SHA256SUMS")
    parser.add_argument("--validate", metavar="FILE", help="validate one payload against its example prefix")
    args = parser.parse_args(argv)

    if args.update_sums:
        update_sums()
        return 0

    if args.validate:
        path = Path(args.validate)
        name = example_contract(path)
        if not name:
            print(f"cannot infer contract from filename: {path.name}", file=sys.stderr)
            return 1
        payload = _load_json(path)
        errors = validate_payload(name, payload)
    else:
        errors = check_all()

    if errors:
        for error in errors:
            print(f"[FAIL] {error}", file=sys.stderr)
        return 1

    print(f"[ok] contracts: {len(SCHEMAS)} schemas, {len(list(EXAMPLE_DIR.glob('*.json')))} examples, SHA256SUMS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

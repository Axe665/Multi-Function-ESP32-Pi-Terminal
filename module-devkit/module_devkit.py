#!/usr/bin/env python3
"""module-devkit：无需 Pi 实机即可开发、测试、签名、本地验签与 mock 联调模块。

无 Pi 全流程：quickstart（init → validate/schema → test → build → package-sign →
verify → mock → firmware）。开发密钥/凭据只生成在本机 `.devkit/`，不入库；开发包不能
直接安装到生产 Pi（除非显式配置开发公钥）。本地 mock 的 LAN 路径覆盖 TLS +
session_open/package_get/data 闭环；BLE/双模只到构建、签名与协议帧层，真实
BlueZ/GATT 链路必须真机验收。

This is intentionally a thin developer-facing wrapper around the repository's
existing C ABI and package_tool.py. It never flashes hardware or installs a
module into a running terminal.

CI gate for data_schema (方案 §3.6：schema check 在 CI 阻断):

    python3 module-devkit/module_devkit.py schema check <module-dir> --ci

`--ci` is the same verdict as `--strict` (undeclared records/fields already
fail in both modes; unverifiable dynamic append payloads additionally fail),
but prints one summary line instead of a [WARN] per dynamic site. A clean
module still exits 0, so it can be dropped into any pipeline unchanged.
Use plain `schema check` for local iteration and `--strict` when you want the
per-site warnings in verbose form.
"""
import argparse
import json
import os
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import platform
from pathlib import Path

KIT = Path(__file__).resolve().parent
ROOT = KIT.parent
TEMPLATE = KIT / "template"
TOOLS = KIT / "tools"
DEFAULT_AARCH64_TOOLCHAIN = KIT / "toolchain" / "module-aarch64.cmake"
TRANSPORT_MODES = ("LAN", "BLE", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST")
QUICKSTART_STEPS = ("init", "validate", "test", "build", "package-sign",
                    "verify", "mock", "firmware")


def run_command(command, **kwargs):
    """打印实际执行的命令再运行，便于 quickstart 日志留存与排错。"""
    print("$ " + " ".join(str(part) for part in command), flush=True)
    return subprocess.run(command, check=True, **kwargs)


def sdk_artifacts_root():
    """定位 dist/sdk 三件套（qt653-arm64 / host-qt / pi-sysroot）。

    devkit 有三种落点，不能只看 KIT.parent：
      <仓库根>/module-devkit                    主 devkit
      旧 SDK 快照里的 module-devkit         兼容探测
      <任意目录>/module-devkit                  独立 SDK
    三件套也可能被使用者放在 devkit 旁边（<devkit>/dist/sdk）。与 toolchain 的
    探测顺序保持一致，两处都改才对得上。
    """
    for base in (KIT, KIT.parent, KIT.parent.parent, KIT.parent.parent.parent):
        candidate = base / "dist" / "sdk"
        if (candidate / "qt653-arm64").exists() or (candidate / "pi-sysroot").exists():
            return candidate
    return KIT.parent / "dist" / "sdk"
REQUIRED = ("id", "name", "version", "module_id", "package_id", "package_version",
            "host_arch", "library", "qml_page", "abi_version", "min_host_api",
            "qt_major", "unload_contract",
            # A-2：宿主 ModuleManager::verifyManifest 强制这四项，devkit 少校验
            # 会让「devkit 全绿、宿主拒载」。
            "control_protocol", "data_protocol", "max_payload", "capabilities")

# A-1：与宿主 DataSchema.cpp::parseManifest 等价的校验规则。
# 改这里必须同步：pi_terminal/src/core/DataSchema.cpp、两份 package_tool.py。
RECORD_NAME_RE = re.compile(r"^[a-z][a-z0-9_]*\.[a-z][a-z0-9_]*$")
FIELD_NAME_RE = re.compile(r"^[a-z][a-z0-9_]*$")
KINDS = ("sample", "measurement", "reading", "event")
FIELD_TYPES = ("int", "double", "bool", "string", "enum")
# A-3：保留字段名。宿主 append()/appendBatch() 会把这些键当元数据剥离，
# 声明成业务字段只会静默丢数据，解析期直接拒载。
RESERVED_FIELDS = ("valid", "recorded_at", "source", "invalid_reason")
SCHEMA_TOP_KEYS = ("version", "records", "kv_keys", "attachments")
RECORD_KEYS = ("kind", "label", "retention_days", "fields", "summary", "stale_after")
SUMMARY_KEYS = ("fields", "format", "stale_after")
FIELD_KEYS = ("type", "unit", "min", "max", "required", "enum", "label", "description")


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _enum_value_matches(field_type, value):
    if field_type == "int":
        return _is_int(value)
    if field_type == "double":
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    if field_type == "bool":
        return isinstance(value, bool)
    if field_type == "string":
        return isinstance(value, str)
    return isinstance(value, (str, int, float, bool))


def validate_data_schema(schema):
    """宿主 data_schema 校验规则的 Python 移植；返回错误串，None = 通过。

    规则以 pi_terminal/src/core/DataSchema.cpp::parseManifest 为准，覆盖
    契约 contracts/manifest/data-schema.v1.json 的约束（含 A-3 保留名）。
    """
    if not isinstance(schema, dict):
        return "MANIFEST_SCHEMA_MISSING: data_schema 必须是对象"
    for key in schema:
        if key not in SCHEMA_TOP_KEYS:
            return f"data_schema 未定义键: {key}"
    if not _is_int(schema.get("version")) or schema.get("version") != 1:
        return "UNSUPPORTED_VERSION: 宿主仅支持 data_schema.version=1"
    attachments = schema.get("attachments")
    if attachments is not None and not isinstance(attachments, bool):
        return "data_schema.attachments 必须是 bool"
    records = schema.get("records")
    if not isinstance(records, dict) or not records:
        return "data_schema.records 必须是非空对象"
    if len(records) > 128:
        return "data_schema.records 超过 128 条"
    for name, record in records.items():
        if not isinstance(name, str) or not RECORD_NAME_RE.fullmatch(name):
            return f"记录名不合法: {name}（必须 kind.semantic，小写字母/数字/下划线）"
        if not isinstance(record, dict):
            return f"{name}: record 必须是对象"
        for key in record:
            if key not in RECORD_KEYS:
                return f"{name}: 未定义键 {key}"
        kind = record.get("kind")
        if kind not in KINDS:
            return f"{name}: kind 必须是 {'/'.join(KINDS)}"
        if name.split(".", 1)[0] != kind:
            return f"{name}: kind 必须与记录名前缀一致"
        if "label" in record:
            label = record["label"]
            if not isinstance(label, str) or not label or len(label) > 64:
                return f"{name}: label 必须是非空字符串且 ≤64 字符"
        if "retention_days" in record:
            retention = record["retention_days"]
            if not _is_int(retention) or not 1 <= retention <= 3650:
                return f"{name}: retention_days 必须是 1..3650 的整数"
        fields = record.get("fields")
        if not isinstance(fields, dict) or not fields:
            return f"{name}: fields 必须是非空对象"
        if len(fields) > 64:
            return f"{name}: 字段数超过 64"
        for field_name, field in fields.items():
            prefix = f"{name}.{field_name}"
            if not isinstance(field_name, str) or len(field_name) > 64 \
                    or not FIELD_NAME_RE.fullmatch(field_name):
                return f"{prefix}: 字段名不合法（小写字母/数字/下划线，≤64）"
            if field_name in RESERVED_FIELDS:
                return (f"SCHEMA_RESERVED_FIELD: {prefix}"
                        f"（{'/'.join(RESERVED_FIELDS)} 由宿主占用，不能声明为业务字段）")
            if not isinstance(field, dict):
                return f"{prefix}: field 必须是对象"
            for key in field:
                if key not in FIELD_KEYS:
                    return f"{prefix}: 未定义键 {key}"
            field_type = field.get("type")
            if field_type not in FIELD_TYPES:
                return f"{prefix}: type 必须是 {'/'.join(FIELD_TYPES)}"
            if "required" in field and not isinstance(field["required"], bool):
                return f"{prefix}: required 必须是 bool"
            if "unit" in field:
                unit = field["unit"]
                if not isinstance(unit, str) or not unit or len(unit) > 32:
                    return f"{prefix}: unit 必须是非空字符串且 ≤32 字符"
            has_min, has_max = "min" in field, "max" in field
            for edge in ("min", "max"):
                if edge in field:
                    edge_value = field[edge]
                    if not isinstance(edge_value, (int, float)) or isinstance(edge_value, bool):
                        return f"{prefix}: {edge} 必须是数值"
            if has_min and has_max and field["min"] > field["max"]:
                return f"{prefix}: min > max"
            if field_type in ("bool", "string", "enum") and (has_min or has_max):
                return f"{prefix}: min/max 只适用于 int/double"
            enum_values = field.get("enum")
            if enum_values is not None:
                if not isinstance(enum_values, list) or not 1 <= len(enum_values) <= 64:
                    return f"{prefix}: enum 必须是 1..64 项的数组"
                seen = set()
                for item in enum_values:
                    if not _enum_value_matches(field_type, item):
                        return f"{prefix}: enum 值类型与 type 不符"
                    marker = json.dumps(item, ensure_ascii=False, sort_keys=True)
                    if marker in seen:
                        return f"{prefix}: enum 值重复"
                    seen.add(marker)
            elif field_type == "enum":
                return f"{prefix}: type=enum 必须提供 enum"
        # 数据胶囊声明（宿主「已连接模块」行）。与 pi_terminal/src/core/DataSchema.cpp
        # 的 summary 解析逐条对齐：字段必须已声明、format 占位符必须是本胶囊字段。
        if "stale_after" in record:
            if not _is_int(record["stale_after"]) or not 30 <= record["stale_after"] <= 86400:
                return f"{name}: stale_after 必须是 30..86400 的整数"
        if "summary" in record:
            summary = record["summary"]
            entries = [summary] if isinstance(summary, dict) else summary
            if not isinstance(entries, list) or not 1 <= len(entries) <= 3:
                return f"{name}: summary 必须是对象或 1..3 项的数组"
            for index, entry in enumerate(entries):
                prefix = f"{name}.summary[{index}]"
                if not isinstance(entry, dict):
                    return f"{prefix}: 必须是对象"
                for key in entry:
                    if key not in SUMMARY_KEYS:
                        return f"{prefix}: 未定义键 {key}"
                entry_fields = entry.get("fields")
                if not isinstance(entry_fields, list) or not 1 <= len(entry_fields) <= 8:
                    return f"{prefix}: fields 必须是 1..8 项的数组"
                seen_fields = set()
                for field_name in entry_fields:
                    if not isinstance(field_name, str) or field_name not in fields:
                        return f"{prefix}: 字段未声明: {field_name}"
                    if field_name in seen_fields:
                        return f"{prefix}: 字段重复: {field_name}"
                    seen_fields.add(field_name)
                if "format" in entry:
                    fmt = entry["format"]
                    if not isinstance(fmt, str) or not fmt or len(fmt) > 120:
                        return f"{prefix}: format 必须是 1..120 字符的字符串"
                    for token in re.findall(r"\{([a-z][a-z0-9_]*)\}", fmt):
                        if token not in seen_fields:
                            return f"{prefix}: format 引用了未声明的字段: {token}"
                if "stale_after" in entry:
                    stale = entry["stale_after"]
                    if not _is_int(stale) or not 30 <= stale <= 86400:
                        return f"{prefix}: stale_after 必须是 30..86400 的整数"
    if "kv_keys" in schema:
        kv_keys = schema["kv_keys"]
        if not isinstance(kv_keys, list) or len(kv_keys) > 64:
            return "kv_keys 必须是 ≤64 项的数组"
        seen = set()
        for item in kv_keys:
            if not isinstance(item, str) or len(item) > 64 or not FIELD_NAME_RE.fullmatch(item):
                return "kv_keys 项必须是小写字母/数字/下划线且 ≤64"
            if item in seen:
                return f"kv_keys 重复: {item}"
            seen.add(item)
    return None


def load_manifest(folder, require_binary=True, require_v3=True, require_data_schema=True):
    path = Path(folder) / "manifest.json"
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise SystemExit(f"invalid manifest.json: {exc}")
    missing = [key for key in REQUIRED if key not in value]
    if missing: raise SystemExit("manifest missing: " + ", ".join(missing))
    if not re.fullmatch(r"[a-z0-9][a-z0-9._-]*", value["id"]):
        raise SystemExit("manifest id must contain lowercase letters, digits, '.', '_' or '-'")
    if not isinstance(value["module_id"], int) or not 1 <= value["module_id"] <= 255:
        raise SystemExit("module_id must be an integer from 1 to 255")
    if value["abi_version"] != 1 or not 1 <= value["min_host_api"] <= 3:
        raise SystemExit("only ABI 1 and host API 1..3 are supported")
    if value["qt_major"] != 6 or value["unload_contract"] != "synchronous-stop-v1":
        raise SystemExit("module must target Qt 6 and synchronous-stop-v1")
    if require_v3:
        if value.get("platform_api") != 2:
            raise SystemExit("platform_api must be 2 (v3 host)")
        if value.get("network_api") not in ("broker", "none"):
            raise SystemExit("network_api must be broker or none")
        if value.get("file_api", "none") not in ("none", "home-read"):
            raise SystemExit("file_api must be none or home-read")
        # 宿主接受 min_host_api 1..3；v3 模块推荐 3，但不再强制 —— 强制会让
        # devkit 比宿主更严，造成反向不同构（A-1/A-2）。
    if require_data_schema:
        schema = value.get("data_schema")
        if not isinstance(schema, dict):
            raise SystemExit("MANIFEST_SCHEMA_MISSING: data_schema.version=1 and records are required")
        error = validate_data_schema(schema)
        if error:
            raise SystemExit(error)
    # A-2：与宿主 ModuleManager::verifyManifest 对齐的四项校验（缺了就是
    # 「devkit 通过、宿主拒载」）。
    control_protocol = value.get("control_protocol")
    data_protocol = value.get("data_protocol")
    if not isinstance(control_protocol, str) or not control_protocol.strip() \
            or len(control_protocol) > 64 \
            or not isinstance(data_protocol, str) or not data_protocol.strip() \
            or len(data_protocol) > 64:
        raise SystemExit("MANIFEST_PROTOCOL_MISSING: control_protocol/data_protocol 必须非空且 ≤64 字符")
    max_payload = value.get("max_payload")
    if not _is_int(max_payload) or not 1 <= max_payload <= 65536:
        raise SystemExit("MANIFEST_MAX_PAYLOAD_INVALID: max_payload 必须是 1..65536 的整数")
    capabilities = value.get("capabilities")
    if not isinstance(capabilities, list) or len(capabilities) > 32:
        raise SystemExit("MANIFEST_CAPABILITIES_INVALID: capabilities 必须是 ≤32 项的数组")
    for capability in capabilities:
        if not isinstance(capability, str) or not capability.strip() or len(capability) > 64:
            raise SystemExit("MANIFEST_CAPABILITIES_INVALID: capabilities 项必须是非空字符串且 ≤64 字符")
    for key in ("library", "qml_page"):
        relative = Path(value[key])
        if relative.is_absolute() or ".." in relative.parts:
            raise SystemExit(f"manifest path escapes package: {value[key]}")
        if key == "library" and not require_binary:
            continue
        path = Path(folder) / relative
        candidates = [path]
        if key == "library":
            candidates.extend((Path(folder) / "build" / relative,
                               Path(folder) / "build" / ("lib" + relative.name
                               if not relative.name.startswith("lib") else relative.name)))
        if not any(candidate.is_file() for candidate in candidates):
            raise SystemExit(f"manifest entry does not exist: {value[key]}")
    return value

LEGACY_RECORDS = {
    "Sample": ("sample.environment", "sample"),
    "Measurement": ("measurement.blood_pressure", "measurement"),
    "Reading": ("reading.generic", "reading"),
}
# A-8：宿主内置 legacy 字段表（pi_terminal/src/core/ModuleDataApi.cpp 的
# legacyFieldsFor()）。schema init 以它为最小骨架，而不是「全库扫描猜类型」；
# 改这里必须同步宿主 legacyFieldsFor()。
LEGACY_SCHEMA = {
    "sample.environment": ("sample", {
        "temperature_c": "double", "humidity_rh": "double", "pressure_hpa": "double",
        "light_lux": "double", "battery_v": "double", "battery_pct": "int"}),
    "measurement.blood_pressure": ("measurement", {
        "systolic": "int", "diastolic": "int", "pulse": "int",
        "unit": "string", "device_model": "string", "measured_at": "int"}),
    "reading.generic": ("reading", {
        "metric": "string", "value": "double", "unit": "string",
        "device_model": "string", "measured_at": "int"}),
}
LEGACY_METADATA = {"source", "valid", "invalid_reason", "device_id", "device_model",
                   "sample_seq", "measured_at", "unit", "metric"}
# appData.append/appendBatch 在宿主侧会把这几项从 payload 里拿走，不参与 schema 校验。
APPEND_METADATA = {"source", "valid", "invalid_reason", "recorded_at"}

APPEND_CALL_RE = re.compile(
    r'\b(?:appData|moduleData)\s*\.\s*'
    r'(appendBatch|append|appendSample|appendMeasurement|appendReading)\s*\(')
VAR_DECL_RE = re.compile(r'\b(?:const|let|var)\s+([A-Za-z_$][A-Za-z0-9_$]*)\s*=\s*')
FUNC_DECL_RE = re.compile(r'\bfunction\s+([A-Za-z_$][A-Za-z0-9_$]*)\s*\(')
FUNC_EXPR_RE = re.compile(
    r'\b(?:const|let|var)\s+([A-Za-z_$][A-Za-z0-9_$]*)\s*=\s*'
    r'(?:async\s*)?function\s*\(')
ARROW_RE = re.compile(
    r'\b(?:const|let|var)\s+([A-Za-z_$][A-Za-z0-9_$]*)\s*=\s*'
    r'(?:async\s*)?(?:\([^()]*\)|[A-Za-z_$][A-Za-z0-9_$]*)\s*=>\s*')
FIELD_ASSIGN_RE = re.compile(
    r'\b([A-Za-z_$][A-Za-z0-9_$]*)\s*\.\s*([A-Za-z_$][A-Za-z0-9_$]*)\s*=\s*')
BRACKET_ASSIGN_RE = re.compile(
    r'\b([A-Za-z_$][A-Za-z0-9_$]*)\s*\[\s*([^\]]+)\s*\]\s*=\s*')
PROPERTY_DECL_RE = re.compile(
    r'\b(?:readonly\s+)?property\s+(var|string|int|double|real|bool)\s+'
    r'([A-Za-z_$][A-Za-z0-9_$]*)')
PROPERTY_INIT_RE = re.compile(
    r'\b(?:readonly\s+)?property\s+(?:var|string|int|double|real|bool)\s+'
    r'([A-Za-z_$][A-Za-z0-9_$]*)\s*:\s*')
QML_TYPE = {"string": "string", "int": "int", "double": "double",
            "real": "double", "bool": "bool", "var": None}

# C++ 侧的 append* 调用。emit_event 的载荷是线上遥测，不是 data_schema；
# 这里只认带明确 record 名的 append*，避免把 history_*/power_*/segments 误报。
CPP_MAP_PREFIX_RE = re.compile(r'\b(?:QVariantMap|QJsonObject|QMap\s*<\s*QString\s*,\s*QVariant\s*>)\s*\{')
CPP_OBJECT_DECL_RE = re.compile(
    r'\b(?:QVariantMap|QJsonObject|QMap\s*<\s*QString\s*,\s*QVariant\s*>)\s+'
    r'([A-Za-z_$][A-Za-z0-9_$]*)\s*(\{|\=)')
CPP_INSERT_RE = re.compile(
    r'\b([A-Za-z_$][A-Za-z0-9_$]*)\s*(?:\.|->)\s*insert\s*\(\s*'
    r'(?:QStringLiteral|QString|QLatin1String)\s*\(\s*["\']([^"\']+)["\']\s*\)')
CPP_LEGACY_CALL_RE = re.compile(
    r'(?<![\w.])(appendSample|appendMeasurement|appendReading)\s*\(')


class ScanIssue:
    def __init__(self, path, line, message):
        self.path = path
        self.line = line
        self.message = message


class ScanResult:
    """静态扫描结果：可推断的记录字段 + 无法静态验证的位置。"""

    def __init__(self):
        self.records = {}
        self.issues = []
        self.calls = 0
        self._issue_keys = set()

    def add_issue(self, path, line, message):
        key = (str(path), line, message)
        if key in self._issue_keys:
            return
        self._issue_keys.add(key)
        self.issues.append(ScanIssue(str(path), line, message))

def _line_of(text, offset):
    return text.count("\n", 0, max(0, offset)) + 1


def _skip_string(text, index):
    quote = text[index]
    index += 1
    while index < len(text):
        if text[index] == "\\":
            index += 2
        elif text[index] == quote:
            return index + 1
        else:
            index += 1
    return index


def _strip_comments(text):
    """去掉注释但保留字符串内容；字符串里的 // 不是注释。"""
    out = list(text)
    index = 0
    while index < len(text):
        char = text[index]
        if char in "\"'`":
            index = _skip_string(text, index)
            continue
        if char == "/" and index + 1 < len(text) and text[index + 1] == "/":
            end = text.find("\n", index)
            if end < 0:
                end = len(text)
            for pos in range(index, end):
                out[pos] = " "
            index = end
            continue
        if char == "/" and index + 1 < len(text) and text[index + 1] == "*":
            end = text.find("*/", index + 2)
            end = len(text) if end < 0 else end + 2
            for pos in range(index, end):
                if out[pos] != "\n":
                    out[pos] = " "
            index = end
            continue
        index += 1
    return "".join(out)


def _find_matching(text, start):
    """start 指向 ( [ { 之一，返回匹配的闭括号下标；失败返回 -1。"""
    pairs = {"(": ")", "[": "]", "{": "}"}
    stack = []
    index = start
    while index < len(text):
        char = text[index]
        if char in "\"'`":
            index = _skip_string(text, index)
            continue
        if char in pairs:
            stack.append(pairs[char])
        elif char in ")]}":
            if not stack or stack[-1] != char:
                return -1
            stack.pop()
            if not stack:
                return index
        index += 1
    return -1


def _split_top_level(body):
    parts = []
    depth = 0
    start = 0
    index = 0
    while index < len(body):
        char = body[index]
        if char in "\"'`":
            index = _skip_string(body, index)
            continue
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
        elif char == "," and depth == 0:
            part = body[start:index].strip()
            if part:
                parts.append(part)
            start = index + 1
        index += 1
    part = body[start:].strip()
    if part:
        parts.append(part)
    return parts


def _read_expression(text, start):
    index = start
    while index < len(text) and text[index].isspace():
        index += 1
    begin = index
    depth = 0
    while index < len(text):
        char = text[index]
        if char in "\"'`":
            index = _skip_string(text, index)
            continue
        if char in "([{":
            depth += 1
        elif char in ")]}":
            if depth == 0:
                break
            depth -= 1
        elif depth == 0 and (char in ";\n" or char == ","):
            break
        index += 1
    return text[begin:index].strip()


def _infer_literal_type(value):
    value = value.strip()
    if value.startswith(('"', "'", "`")):
        return "string"
    if value in ("true", "false"):
        return "bool"
    if value in ("null", "undefined"):
        return None
    if re.fullmatch(r"-?\d+", value):
        return "int"
    if re.fullmatch(r"-?\d+\.\d+(?:[eE][+-]?\d+)?", value):
        return "double"
    return None


def _resolve_type(expr, env, functions, result, path, line, depth=0):
    """尽力推断一个表达式的标量类型；推断不了返回 None（不猜）。"""
    expr = expr.strip()
    if not expr:
        return None
    literal = _infer_literal_type(expr)
    if literal:
        return literal
    if expr.startswith("("):
        close = _find_matching(expr, 0)
        if close == len(expr) - 1:
            return _resolve_type(expr[1:close], env, functions, result, path, line, depth + 1)
    if expr.startswith("!"):
        return "bool"
    if re.match(r"Boolean\s*\(", expr):
        return "bool"
    if re.match(r"parseInt\s*\(", expr):
        return "int"
    if re.match(r"(?:String|JSON\.stringify)\s*\(", expr):
        return "string"
    if re.match(r"(?:Date\.now|performance\.now)\s*\(", expr):
        return "int"
    member = re.fullmatch(
        r"([A-Za-z_$][A-Za-z0-9_$]*)\s*\.\s*([A-Za-z_$][A-Za-z0-9_$]*)", expr)
    if member:
        target = env.get(member.group(1))
        return target.get(member.group(2)) if isinstance(target, dict) else None
    if re.fullmatch(r"[A-Za-z_$][A-Za-z0-9_$]*", expr):
        value = env.get(expr)
        return value if isinstance(value, str) else None
    return None


def _cpp_key(expr):
    """从 C++ 的 QStringLiteral("x") / "x" / QString("x") 里取字段名。"""
    expr = expr.strip()
    match = re.fullmatch(r"([\"'])(.*?)\1", expr, re.S)
    if match:
        return match.group(2)
    match = re.fullmatch(
        r"(?:QStringLiteral|QString|QLatin1String|QString::fromLatin1)\s*\(\s*"
        r"([\"'])(.*?)\1\s*\)", expr, re.S)
    if match:
        return match.group(2)
    return None


def _parse_cpp_map(body, result, path, line, report):
    """QVariantMap{{"k", v}, ...} / QJsonObject{{QStringLiteral("k"), v}, ...}。

    C++ 只认字段名，不猜类型：schema check 只回答“字段有没有声明”，
    schema init 也不会拿 C++ 表达式伪造类型。
    """
    fields = {}
    for part in _split_top_level(body):
        entry = part.strip()
        if not entry:
            continue
        if entry.startswith("{") and _find_matching(entry, 0) == len(entry) - 1:
            pieces = _split_top_level(entry[1:-1])
            if not pieces:
                continue
            key = _cpp_key(pieces[0])
            if key:
                fields[key] = None
            else:
                fields["__dynamic__"] = True
                if report:
                    result.add_issue(path, line,
                                     f"dynamic C++ key cannot be verified: {pieces[0][:48]}")
            continue
        key = _cpp_key(entry)
        if key:
            fields[key] = None
    return fields


def _resolve_object(expr, env, functions, result, path, line, depth=0, report=False):
    """把一个表达式解析成 {field: type-or-None}；无法确定返回 None。

    report=False 用于探索变量（不产生警告）；只有 append 的参数才 report=True，
    避免把文件里每个普通对象/函数调用都报成 schema 问题。
    """
    expr = expr.strip()
    if not expr:
        return None
    if depth > 8:
        if report:
            result.add_issue(path, line, "payload nesting too deep; static resolution stopped")
        return None
    cpp_map = CPP_MAP_PREFIX_RE.match(expr)
    if cpp_map:
        open_pos = expr.find("{", cpp_map.start())
        close = _find_matching(expr, open_pos)
        if close > open_pos:
            return _parse_cpp_map(expr[open_pos + 1:close], result, path, line, report)
    if expr.startswith("{"):
        close = _find_matching(expr, 0)
        if close == len(expr) - 1:
            return _parse_object(expr[1:close], env, functions, result, path, line,
                                 depth, report)
    if expr.startswith("("):
        close = _find_matching(expr, 0)
        if close == len(expr) - 1:
            return _resolve_object(expr[1:close], env, functions, result, path, line,
                                   depth + 1, report)
    assign = re.match(r"Object\.(assign|freeze)\s*\(", expr)
    if assign:
        open_pos = expr.find("(", assign.start())
        close = _find_matching(expr, open_pos)
        if close < 0:
            return None
        args = _split_top_level(expr[open_pos + 1:close])
        if assign.group(1) == "freeze":
            return (_resolve_object(args[0], env, functions, result, path, line,
                                    depth + 1, report) if args else None)
        merged = {}
        for arg in args:
            if arg.strip() == "{}":
                continue
            obj = _resolve_object(arg, env, functions, result, path, line,
                                  depth + 1, report)
            if obj is None:
                if report:
                    result.add_issue(path, line,
                                     "Object.assign() argument cannot be resolved statically")
                continue
            merged.update(obj)
        return merged
    if re.fullmatch(r"[A-Za-z_$][A-Za-z0-9_$]*", expr):
        value = env.get(expr)
        if not isinstance(value, dict):
            return None
        if report and value.get("__dynamic__"):
            result.add_issue(path, line,
                             f"{expr} contains a computed key; cannot verify statically")
        return {name: kind for name, kind in value.items() if not name.startswith("__")}
    call = re.fullmatch(r"([A-Za-z_$][A-Za-z0-9_$]*)\s*\(.*\)", expr, re.S)
    if call:
        return _resolve_function(call.group(1), env, functions, result, path, line,
                                 depth + 1, report)
    return None


def _parse_object(body, env, functions, result, path, line, depth, report):
    fields = {}
    for part in _split_top_level(body):
        if part.startswith("..."):
            spread = _resolve_object(part[3:], env, functions, result, path, line,
                                     depth + 1, report)
            if spread is None:
                if report:
                    result.add_issue(path, line,
                                     f"spread source cannot be resolved: {part[:48]}")
            else:
                fields.update(spread)
            continue
        if part.startswith("["):
            # 变量里遇到动态键时先打标记；等这个变量真的被 append 用到再告警。
            fields["__dynamic__"] = True
            if report:
                result.add_issue(path, line,
                                 f"computed key cannot be verified statically: {part[:48]}")
            continue
        match = (re.match(r'^"([^"]+)"\s*:\s*(.*)$', part, re.S)
                 or re.match(r"^'([^']+)'\s*:\s*(.*)$", part, re.S)
                 or re.match(r'^([A-Za-z_$][A-Za-z0-9_$]*)\s*:\s*(.*)$', part, re.S))
        if match:
            fields[match.group(1)] = _resolve_type(
                match.group(2), env, functions, result, path, line, depth + 1)
            continue
        shorthand = re.fullmatch(r"[A-Za-z_$][A-Za-z0-9_$]*", part)
        if shorthand:
            fields[part] = None
            continue
        if re.match(r"^[A-Za-z_$][A-Za-z0-9_$]*\s*\(", part):
            continue
        if report:
            result.add_issue(path, line, f"object entry cannot be parsed: {part[:48]}")
    return fields


def _extract_returns(body):
    returns = []
    depth = 0
    index = 0
    while index < len(body):
        char = body[index]
        if char in "\"'`":
            index = _skip_string(body, index)
            continue
        if char == "{":
            depth += 1
            index += 1
            continue
        if char == "}":
            depth = max(0, depth - 1)
            index += 1
            continue
        if depth == 0 and body.startswith("return", index):
            before = body[index - 1] if index else ""
            after = body[index + 6] if index + 6 < len(body) else ""
            if ((not before or not (before.isalnum() or before in "_$"))
                    and (not after or not (after.isalnum() or after in "_$"))):
                expr = _read_expression(body, index + 6)
                if expr:
                    returns.append(expr)
                index += 6
                continue
        index += 1
    return returns


def _collect_functions(text, path, result):
    functions = {}

    def add(name, body, expr, line):
        functions.setdefault(name, {"body": body, "expr": expr,
                                    "path": path, "line": line})

    for match in FUNC_DECL_RE.finditer(text):
        close = _find_matching(text, match.end() - 1)
        if close < 0:
            continue
        brace = text.find("{", close + 1)
        if brace < 0 or text[close + 1:brace].strip():
            continue
        end = _find_matching(text, brace)
        if end > brace:
            add(match.group(1), text[brace + 1:end], None, _line_of(text, match.start()))

    for match in FUNC_EXPR_RE.finditer(text):
        close = _find_matching(text, match.end() - 1)
        if close < 0:
            continue
        brace = text.find("{", close + 1)
        if brace < 0:
            continue
        end = _find_matching(text, brace)
        if end > brace:
            add(match.group(1), text[brace + 1:end], None, _line_of(text, match.start()))

    for match in ARROW_RE.finditer(text):
        pos = match.end()
        while pos < len(text) and text[pos].isspace():
            pos += 1
        if pos >= len(text):
            continue
        if text[pos] == "{":
            end = _find_matching(text, pos)
            if end > pos:
                add(match.group(1), text[pos + 1:end], None,
                    _line_of(text, match.start()))
        elif text[pos] == "(":
            end = _find_matching(text, pos)
            if end > pos:
                add(match.group(1), "", text[pos:end + 1],
                    _line_of(text, match.start()))
    return functions


def _collect_variables(text, functions, result, path, base_env=None):
    env = dict(base_env or {})
    for match in PROPERTY_DECL_RE.finditer(text):
        env[match.group(2)] = QML_TYPE[match.group(1)]
    for match in PROPERTY_INIT_RE.finditer(text):
        name = match.group(1)
        expr = _read_expression(text, match.end())
        if not expr or expr.startswith("{"):
            # `property string x: { ... }` 是 QML 绑定块，不是对象字面量；
            # 对象字面量在 QML 里必须写成 `({ ... })`。
            continue
        obj = _resolve_object(expr, env, functions, result, path,
                              _line_of(text, match.start()))
        if obj is not None:
            env[name] = obj
        else:
            kind = _resolve_type(expr, env, functions, result, path,
                                 _line_of(text, match.start()))
            if kind:
                env[name] = kind
    for match in VAR_DECL_RE.finditer(text):
        name = match.group(1)
        expr = _read_expression(text, match.end())
        if not expr:
            continue
        line = _line_of(text, match.start())
        obj = _resolve_object(expr, env, functions, result, path, line)
        if obj is not None:
            env[name] = obj
            continue
        kind = _resolve_type(expr, env, functions, result, path, line)
        if kind:
            env[name] = kind
    for match in CPP_OBJECT_DECL_RE.finditer(text):
        name = match.group(1)
        start = match.end() - 1 if match.group(2) == "{" else match.end()
        expr = _read_expression(text, start)
        if not expr.startswith("{"):
            continue
        close = _find_matching(expr, 0)
        if close == len(expr) - 1:
            env[name] = _parse_cpp_map(expr[1:close], result, path,
                                       _line_of(text, match.start()), report=False)
    for match in FIELD_ASSIGN_RE.finditer(text):
        target, field = match.group(1), match.group(2)
        current = env.get(target)
        if not isinstance(current, dict):
            continue
        expr = _read_expression(text, match.end())
        if not expr:
            continue
        current[field] = _resolve_type(expr, env, functions, result, path,
                                       _line_of(text, match.start()))
    for match in BRACKET_ASSIGN_RE.finditer(text):
        target, key = match.group(1), match.group(2).strip()
        current = env.get(target)
        if not isinstance(current, dict):
            continue
        literal = _cpp_key(key)
        if not literal:
            # 先标记；等这个对象真的被 append 用到再告警，避免误报普通 UI 字典。
            current["__dynamic__"] = True
            continue
        expr = _read_expression(text, match.end())
        current[literal] = _resolve_type(
            expr, env, functions, result, path, _line_of(text, match.start()))
    for match in CPP_INSERT_RE.finditer(text):
        target, key = match.group(1), match.group(2)
        current = env.get(target)
        if not isinstance(current, dict):
            current = {}
            env[target] = current
        current[key] = None
    return env


def _resolve_function(name, caller_env, functions, result, path, line, depth=0, report=False):
    function = functions.get(name)
    if not function:
        if report:
            result.add_issue(path, line, f"cannot resolve function {name}()")
        return None
    if depth > 8:
        return None
    local = _collect_variables(function["body"], functions, result,
                               function["path"], caller_env)
    if function["expr"] is not None:
        obj = _resolve_object(function["expr"], local, functions, result,
                              function["path"], function["line"], depth + 1, report)
        if obj is None and report:
            result.add_issue(function["path"], function["line"],
                             f"function {name}() return value cannot be resolved statically")
        return obj
    merged = {}
    resolved = False
    for expr in _extract_returns(function["body"]):
        obj = _resolve_object(expr, local, functions, result,
                              function["path"], function["line"], depth + 1, report)
        if obj is None:
            if report:
                result.add_issue(function["path"], function["line"],
                                 f"function {name}() return value cannot be resolved statically")
            continue
        merged.update(obj)
        resolved = True
    return merged if resolved else None


def _merge_fields(result, record, fields, path, line):
    target = result.records.setdefault(record, {})
    for name, kind in fields.items():
        if name.startswith("__") or name in APPEND_METADATA:
            continue
        if name not in target:
            target[name] = kind
        elif target[name] is None and kind is not None:
            target[name] = kind
        elif kind is not None and target[name] is not None and target[name] != kind:
            result.add_issue(path, line,
                             f"{record}.{name}: inferred type {kind} conflicts with {target[name]}")


def _record_name(arg, result, path, line):
    arg = arg.strip()
    key = _cpp_key(arg)
    if key:
        return key
    result.add_issue(path, line, f"dynamic record name cannot be verified: {arg[:48]}")
    return None


def _scan_payload(result, record, expr, env, functions, path, line, legacy=False):
    obj = _resolve_object(expr, env, functions, result, path, line, report=True)
    if obj is None:
        result.add_issue(path, line, f"payload for {record} cannot be resolved statically")
        return
    if legacy:
        obj = {name: kind for name, kind in obj.items() if name not in LEGACY_METADATA}
    _merge_fields(result, record, obj, path, line)


def _scan_file(path, text, functions, result):
    env = _collect_variables(text, functions, result, path)
    for match in APPEND_CALL_RE.finditer(text):
        method = match.group(1)
        line = _line_of(text, match.start())
        open_pos = match.end() - 1
        close = _find_matching(text, open_pos)
        if close < 0:
            result.add_issue(path, line, f"{method}() call is not closed")
            continue
        args = _split_top_level(text[open_pos + 1:close])
        result.calls += 1
        if method == "appendBatch":
            if len(args) < 2:
                result.add_issue(path, line, "appendBatch() needs record and rows")
                continue
            record = _record_name(args[0], result, path, line)
            if not record:
                continue
            rows = args[1].strip()
            if not (rows.startswith("[") and _find_matching(rows, 0) == len(rows) - 1):
                result.add_issue(path, line,
                                 f"appendBatch() rows for {record} are not an array literal")
                continue
            for row in _split_top_level(rows[1:-1]):
                _scan_payload(result, record, row, env, functions, path, line)
        elif method == "append":
            if len(args) < 2:
                result.add_issue(path, line, "append() needs record and payload")
                continue
            record = _record_name(args[0], result, path, line)
            if not record:
                continue
            _scan_payload(result, record, args[1], env, functions, path, line)
        else:
            legacy = method[len("append"):]
            if legacy not in LEGACY_RECORDS:
                continue
            if not args:
                result.add_issue(path, line, f"{method}() needs a payload")
                continue
            _scan_payload(result, LEGACY_RECORDS[legacy][0], args[0], env,
                          functions, path, line, legacy=True)

    # C++ 模块可能直接调用 appendSample/appendMeasurement/appendReading；
    # 带 receiver 的 moduleData.appendSample 已由上面的 APPEND_CALL_RE 处理。
    # 只在 C/C++ 文件里扫：QML 里的 `function appendSample()` 是声明，不是调用。
    if path.suffix not in (".cpp", ".cc", ".cxx", ".h", ".hpp"):
        return
    for match in CPP_LEGACY_CALL_RE.finditer(text):
        method = match.group(1)
        line = _line_of(text, match.start())
        open_pos = match.end() - 1
        close = _find_matching(text, open_pos)
        if close < 0:
            result.add_issue(path, line, f"{method}() call is not closed")
            continue
        args = _split_top_level(text[open_pos + 1:close])
        result.calls += 1
        legacy = method[len("append"):]
        if legacy not in LEGACY_RECORDS:
            continue
        if not args:
            result.add_issue(path, line, f"{method}() needs a payload")
            continue
        _scan_payload(result, LEGACY_RECORDS[legacy][0], args[0], env,
                      functions, path, line, legacy=True)


def scan_sources(project):
    """静态扫描 append 调用，返回 ScanResult。

    能解析：对象字面量、变量、字段赋值、展开、Object.assign、同文件/跨文件
    函数返回值。无法静态确定的动态键、函数返回值会进入 issues，由
    schema check 打印 [WARN]（--ci 下只打一行汇总）；--strict/--ci 下
    按失败处理。宿主运行时 DataSchema::validateRecord 仍是最终防线。
    """
    result = ScanResult()
    sources = []
    root = Path(project)
    for path in sorted(root.rglob("*")):
        if path.suffix not in (".cpp", ".cc", ".cxx", ".h", ".hpp", ".qml"):
            continue
        if "build" in path.parts or "node_modules" in path.parts:
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        sources.append((path, _strip_comments(text)))
    functions = {}
    for path, text in sources:
        functions.update(_collect_functions(text, path, result))
    for path, text in sources:
        _scan_file(path, text, functions, result)
    return result

def schema_draft(project):
    """生成 data_schema 草稿（A-8）。

    行为与文档 §3.6 对齐：以宿主 legacy 字段表为主推导最小 schema；
    源码里出现的自定义 record 仍按扫描结果补齐（类型推断不出时用 string）。
    生成的草稿必定通过 validate_data_schema（否则抛 SystemExit）。
    """
    result = scan_sources(project)
    records = {}
    for record, fields in sorted(result.records.items()):
        if not fields:
            continue
        if record in LEGACY_SCHEMA:
            kind, legacy_types = LEGACY_SCHEMA[record]
            # 只保留扫描到且属于 legacy 表的字段；扫不到字段时用整张表。
            names = [name for name in sorted(fields) if name in legacy_types]
            typed = {name: legacy_types[name] for name in names}
            if not typed:
                typed = dict(legacy_types)
        else:
            kind = record.split(".", 1)[0]
            if kind not in KINDS:
                raise SystemExit(
                    f"record {record} 的前缀不是合法 kind（{'/'.join(KINDS)}）；"
                    " 请在源码里改成 kind.semantic 形式")
            typed = {name: (typ or "string") for name, typ in sorted(fields.items())
                     if name not in RESERVED_FIELDS}
        if not typed:
            continue
        records[record] = {
            "kind": kind,
            "label": record,
            "retention_days": 365,
            "fields": {name: {"type": typ, "required": False}
                       for name, typ in sorted(typed.items())},
        }
    draft = {"version": 1, "records": records, "kv_keys": []}
    error = validate_data_schema(draft)
    if error:
        raise SystemExit(f"generated data_schema is invalid: {error}")
    return draft

def schema_init(project):
    project = Path(project).resolve()
    manifest_path = project / "manifest.json"
    manifest = load_manifest(project, require_binary=False, require_v3=False, require_data_schema=False)
    if "data_schema" in manifest:
        raise SystemExit("manifest already has data_schema; refusing to overwrite")
    draft = schema_draft(project)
    if not draft["records"]:
        raise SystemExit("no appData.append/append* calls with literal fields found; add data_schema manually")
    manifest["data_schema"] = draft
    manifest.setdefault("platform_api", 2)
    manifest.setdefault("network_api", "none")
    manifest.setdefault("file_api", "none")
    if manifest.get("min_host_api", 0) < 3:
        manifest["min_host_api"] = 3
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"data_schema draft written: {len(draft['records'])} records"
          "（以宿主 legacy 字段表为骨架，字段名取自源码扫描）")

def schema_check(project, strict=False, ci=False):
    """校验 manifest 的 data_schema 与源码 append 调用是否一致。

    退出码语义（不要改）：
      0  没有 issue（CI 模式同样返回 0，干净树可直接进流水线）；
      1  存在未声明的 record/字段，或 --strict/--ci 下存在无法静态确定的
         append 载荷。
    --ci 与 --strict 判定完全等价，只是把逐条 [WARN] 收敛成一行汇总，
    避免 CI 日志被刷屏；明细位置仍打印前 5 个，便于定位。
    """
    project = Path(project).resolve()
    manifest = load_manifest(project, require_binary=False, require_v3=False, require_data_schema=False)
    schema = manifest.get("data_schema")
    if not isinstance(schema, dict):
        raise SystemExit("MANIFEST_SCHEMA_MISSING: manifest has no data_schema")
    # A-1：check 先跑与宿主同构的 schema 校验，再比对源码字段。
    error = validate_data_schema(schema)
    if error:
        raise SystemExit("schema invalid: " + error)
    result = scan_sources(project)
    problems = []
    for record, fields in sorted(result.records.items()):
        declared = schema.get("records", {}).get(record)
        if not declared:
            problems.append(f"record not declared: {record}")
            continue
        declared_fields = declared.get("fields", {})
        for field in sorted(fields):
            if field not in declared_fields:
                problems.append(f"field not declared: {record}.{field}")
    if not ci:
        # 本地模式保留逐条 [WARN]，方便边改边看；CI 模式只留下面的一行汇总。
        for issue in result.issues:
            print(f"[WARN] {issue.path}:{issue.line}: {issue.message}", file=sys.stderr)
    if problems:
        for problem in problems:
            print(f"[FAIL] {problem}", file=sys.stderr)
        raise SystemExit(1)
    if (strict or ci) and result.issues:
        if ci:
            # ScanIssue.path 是字符串（add_issue 里 str(path) 了），不是 Path。
            preview = ", ".join(f"{Path(issue.path).name}:{issue.line}"
                                for issue in result.issues[:5])
            more = ("" if len(result.issues) <= 5
                    else f", +{len(result.issues) - 5} more")
            print(f"[FAIL] {len(result.issues)} dynamic append site(s) cannot be "
                  f"verified statically ({preview}{more}); make them literal or "
                  "drop --ci/--strict", file=sys.stderr)
        else:
            print(f"[FAIL] {len(result.issues)} dynamic site(s) cannot be verified statically;"
                  " remove --strict or make them literal", file=sys.stderr)
        raise SystemExit(1)
    suffix = (f", {len(result.issues)} dynamic site(s) not statically verifiable"
              if result.issues else "")
    print(f"schema check ok: {len(result.records)} records, {result.calls} append calls{suffix}")

def schema_migrate(project, target, force=False):
    project = Path(project).resolve()
    manifest_path = project / "manifest.json"
    manifest = load_manifest(project, require_binary=False, require_v3=False, require_data_schema=False)
    schema = manifest.get("data_schema")
    if not isinstance(schema, dict):
        raise SystemExit("MANIFEST_SCHEMA_MISSING: run schema init first")
    error = validate_data_schema(schema)
    if error:
        raise SystemExit("schema invalid before migrate: " + error)
    current = schema.get("version", 0)
    # 方案 §3.2：version 是"只增不改"的 schema 版本，但宿主当前只支持 1；
    # migrate 只做加字段/加记录，不能把 version 顶到宿主读不了的 2。
    if target > 1:
        raise SystemExit("--to > 1 is not supported by the host yet; keep data_schema.version=1")
    if target < current:
        raise SystemExit(f"--to {target} would downgrade schema version {current}")
    result = scan_sources(project)
    found = result.records
    for issue in result.issues:
        print(f"[WARN] {issue.path}:{issue.line}: {issue.message}", file=sys.stderr)
    added, removed, changed = [], [], []
    for record, fields in sorted(found.items()):
        if not fields:
            continue
        declared = schema.setdefault("records", {}).setdefault(record, {
            "kind": record.split(".", 1)[0], "label": record, "retention_days": 365, "fields": {}})
        declared_fields = declared.setdefault("fields", {})
        for field, kind in sorted(fields.items()):
            if kind is None:
                # 字段名能静态看到，但类型推断不了：保留已声明字段，不猜类型。
                continue
            if field not in declared_fields:
                declared_fields[field] = {"type": kind, "required": False}
                added.append(f"{record}.{field}")
            elif declared_fields[field].get("type") != kind:
                changed.append((record, field, declared_fields[field].get("type"), kind))
        # Only records actually seen in source are candidates for removal; a
        # record with no static append call may be populated dynamically.
        for field in sorted(set(declared_fields) - set(fields)):
            removed.append(f"{record}.{field}")

    if (removed or changed) and not force:
        print("[FAIL] schema migrate would change/remove declared fields:", file=sys.stderr)
        for item in removed:
            print(f"  - {item}", file=sys.stderr)
        for record, field, old, new in changed:
            print(f"  ~ {record}.{field}: {old} -> {new}", file=sys.stderr)
        print("re-run with --force after reviewing the impact list", file=sys.stderr)
        raise SystemExit(1)

    if force:
        # 方案 §3.6「删改字段要求显式 --force 并打印影响面」：--force 是执行前的
        # 显式确认，打印影响面后继续应用删除/修改（影响面写 stdout，便于 CI 留档）。
        print("[impact] --force 已确认，开始应用以下删改：")
        for item in removed:
            print(f"  - {item}")
        for record, field, old, new in changed:
            print(f"  ~ {record}.{field}: {old} -> {new}")
        records = schema.setdefault("records", {})
        # record 名本身带点（measurement.blood_pressure），必须从右侧切分。
        for item in removed:
            record_name, _, field_name = item.rpartition(".")
            declared = records.get(record_name)
            if isinstance(declared, dict):
                fields = declared.get("fields")
                if isinstance(fields, dict):
                    fields.pop(field_name, None)
        for record, field, _old, new in changed:
            declared = records.get(record)
            if isinstance(declared, dict):
                fields = declared.get("fields")
                if isinstance(fields, dict):
                    entry = fields.get(field)
                    if isinstance(entry, dict):
                        entry["type"] = new

    schema["version"] = 1
    error = validate_data_schema(schema)
    if error:
        raise SystemExit("schema invalid after migrate: " + error)
    manifest.setdefault("platform_api", 2)
    manifest.setdefault("network_api", "none")
    manifest.setdefault("file_api", "none")
    if manifest.get("min_host_api", 0) < 3:
        manifest["min_host_api"] = 3
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"schema migrated to v{target}; added {len(added)}, removed {len(removed)}, changed {len(changed)}")
    for item in added:
        print("  +", item)

def init_project(destination, module_id, name):
    destination = Path(destination)
    if destination.exists() and any(destination.iterdir()):
        raise SystemExit(f"destination is not empty: {destination}")
    destination.mkdir(parents=True, exist_ok=True)
    skip_parts = {"build", "build-test", "dist", "keys", ".devkit", "__pycache__", ".git"}
    for source in TEMPLATE.rglob("*"):
        if not source.is_file() or source.suffix == ".pyc" or skip_parts & set(source.parts):
            continue
        target = destination / source.relative_to(TEMPLATE)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(source.read_text(encoding="utf-8").replace("@MODULE_ID@", str(module_id)).replace("@MODULE_NAME@", name), encoding="utf-8")
    # 占位嵌入包：只让 idf.py 能编译；签名后由 prepare-firmware 覆盖。
    firmware = destination / "firmware"
    firmware.mkdir(parents=True, exist_ok=True)
    (firmware / "embedded_package.json").write_text(json.dumps(
        {"placeholder": True, "note": "generated by module_devkit.py init; replace with a signed package"},
        ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (firmware / "embedded_package.tar.zst").write_bytes(b"")
    print(f"created {destination}")
    print("下一步：运行 module_devkit.py quickstart（或依次 build → package-sign → verify → mock → firmware）；"
          "BLE/双模真实链路仍需真机验收")

def stage_project(project, build, destination, arch):
    """Prepare an unsigned package; signing may stay on a separate machine."""
    project, build, destination = Path(project).resolve(), Path(build).resolve(), Path(destination).resolve()
    manifest = load_manifest(project, require_binary=False)
    arch = "aarch64" if arch == "arm64" else arch
    if arch not in ("aarch64", "x86_64") or arch not in manifest["host_arch"]:
        raise SystemExit("target architecture must be declared in host_arch")
    library = build / manifest["library"]
    if not library.is_file() or library.is_symlink(): raise SystemExit("missing/non-regular built library")
    elf = library.read_bytes()[:20]
    if elf[:6] != b'\x7fELF\x02\x01' or int.from_bytes(elf[18:20], 'little') != {"aarch64": 183, "x86_64": 62}[arch]:
        raise SystemExit("built ELF architecture differs from --arch; refusing to package")
    if destination.exists() and any(destination.iterdir()): raise SystemExit("staging directory must be empty")
    qml = project / "qml"
    if qml.is_symlink() or any(p.is_symlink() for p in qml.rglob("*")):
        raise SystemExit("symlink QML resources are not allowed")
    destination.mkdir(parents=True, exist_ok=True)
    target = destination / manifest["library"]; target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(library, target)
    shutil.copyfile(project / "manifest.json", destination / "manifest.json")
    shutil.copytree(qml, destination / "qml")
    load_manifest(destination)
    print(f"unsigned package ready: {destination}")

def _check_no_host_rpath(library, arch):
    """拒绝把开发机路径写进 RUNPATH 的产物。

    交叉编译时 CMake 默认会把链接到的 Qt 绝对路径写进 RUNPATH。模块最终跑在目标机上，
    那条路径不存在，加载会失败；而失败现场（宿主日志里的 dlopen 报错）离构建很远，
    很难联想到是构建产物的问题。所以在这里直接拦住。
    """
    if not Path(library).is_file():
        return
    library = Path(library)
    try:
        out = subprocess.run(["readelf", "-d", str(library)], capture_output=True, text=True)
    except OSError:
        return  # 没有 readelf 就跳过，不作为失败条件
    if out.returncode != 0:
        return
    for line in out.stdout.splitlines():
        if ("RPATH" not in line and "RUNPATH" not in line):
            continue
        entry = line.split("[", 1)[-1].rstrip("]").strip()
        for part in entry.split(":"):
            # $ORIGIN 之类的相对展开是安全的；绝对路径一定来自构建机。
            # 模块在目标机上由宿主进程加载，宿主自己的 RUNPATH/LD_LIBRARY_PATH
            # 决定 Qt 从哪来，模块不需要也不该带 RUNPATH。
            if part.startswith("/"):
                raise SystemExit(
                    f"{library.name} 的 RPATH/RUNPATH 含绝对路径：{part}\n"
                    "模块在目标机上按这条路径找不到 Qt。用 devkit 自带的 "
                    "<devkit>/toolchain/module-aarch64.cmake（它会关闭 RPATH），"
                    "或在你的 CMakeLists 里设置 INSTALL_RPATH \"\" / SKIP_BUILD_RPATH ON。")


def doctor():
    """检查开发机是否具备构建、签名、交叉编译模块的条件。"""
    failed = False
    for name, command in (("python3", ["python3", "--version"]),
                          ("cmake", ["cmake", "--version"]),
                          ("c++", ["c++", "--version"]),
                          ("zstd", ["zstd", "--version"]),
                          ("ctest", ["ctest", "--version"])):
        try:
            subprocess.run(command, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, check=True)
        except (OSError, subprocess.CalledProcessError):
            print(f"MISSING {name}")
            failed = True
        else:
            print(f"OK      {name}")
    try:
        import cryptography  # noqa: F401
    except ImportError:
        print("MISSING python package cryptography")
        failed = True
    else:
        print("OK      python package cryptography")

    qt = default_qt_prefix()
    if qt:
        print(f"OK      Qt6 host {qt_version(qt) or '(unknown)'} ({qt})")
    else:
        print("MISSING Qt6 host（宿主插件、离线测试与本地 mock 需要 Qt 6.5.3 开发包；"
              "用 --qt-prefix 或 ORPI_HOST_QT 指定）")
        failed = True

    try:
        subprocess.run(["idf.py", "--version"], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=True)
    except (OSError, subprocess.CalledProcessError):
        export = find_idf_export()
        if export:
            print(f"INFO    idf.py 未在当前 PATH（quickstart/firmware 会自动 source {export}）")
        else:
            print("INFO    idf.py (仅固件构建需要；先 source ~/esp/esp-idf-5.5/export.sh，"
                  "或用 --idf-export 指定 export.sh)")
    else:
        print("OK      idf.py")

    cjson = any(Path(path).is_file() for path in
                ("/usr/include/cjson/cJSON.h", "/usr/include/cJSON.h"))
    if cjson or os.environ.get("CJSON_CFLAGS"):
        print("OK      cJSON headers（协议帧层主机自检）")
    else:
        print("INFO    cJSON headers 缺失（BLE/双模协议帧自检需要；sudo apt install libcjson-dev）")

    # ---- 交叉编译 aarch64 模块所需的条件 ----
    print("-- aarch64 交叉编译（Qt 6.5.3）--")
    cross_ok = True
    compiler = None
    for candidate in ("aarch64-linux-gnu-g++-12", "aarch64-linux-gnu-g++"):
        found = shutil.which(candidate)
        if found:
            compiler = found
            break
    if compiler:
        print(f"OK      {Path(compiler).name}")
    else:
        print("MISSING aarch64-linux-gnu-g++（apt install g++-aarch64-linux-gnu）")
        cross_ok = False

    if DEFAULT_AARCH64_TOOLCHAIN.is_file():
        print(f"OK      devkit toolchain ({DEFAULT_AARCH64_TOOLCHAIN.relative_to(KIT)})")
    else:
        print(f"MISSING {DEFAULT_AARCH64_TOOLCHAIN}（devkit 自带文件缺失）")
        cross_ok = False

    # 三件套：环境变量优先，其次 dist/sdk（落点可能是仓库根，也可能是 SDK 副本）
    artifacts = sdk_artifacts_root()
    env = os.environ
    qt = env.get("ORPI_QT_PREFIX") or ""
    if not qt:
        for candidate in (artifacts / "qt653-arm64",
                          artifacts / "orpi-qt653-aarch64-dev"):
            if candidate.exists():
                qt = str(candidate)
                break
    if qt and Path(qt).exists():
        version = qt_version(qt)
        if version and version.split(".")[:2] < ["6", "5"]:
            print(f"FAIL    aarch64 Qt 是 {version}，低于项目基线 6.5.x")
            cross_ok = False
        else:
            print(f"OK      aarch64 Qt {version or '(unknown)'} ({qt})")
    else:
        print("MISSING aarch64 Qt 6.5.3 开发树"
              "（把三件套放到 <devkit>/dist/sdk，或设置 ORPI_QT_PREFIX）")
        cross_ok = False

    sysroot = env.get("ORPI_SYSROOT") or ""
    if not sysroot and (artifacts / "pi-sysroot").exists():
        sysroot = str(artifacts / "pi-sysroot")
    if sysroot and Path(sysroot).is_dir():
        print(f"OK      aarch64 sysroot ({sysroot})")
    else:
        print("MISSING aarch64 sysroot"
              "（<devkit>/dist/sdk/pi-sysroot，或设置 ORPI_SYSROOT）")
        cross_ok = False

    if not cross_ok:
        print("INFO    交叉编译条件不全：只能构建 native 模块（--arch x86_64）")
    return failed


def resolve_arch(arch):
    if arch in (None, "native"):
        return "aarch64" if platform.machine() in ("aarch64", "arm64") else "x86_64"
    if arch == "arm64":
        return "aarch64"
    if arch not in ("aarch64", "x86_64"):
        raise SystemExit("--arch must be native, aarch64, or x86_64")
    return arch


def resolve_qt_prefix(qt_prefix):
    if qt_prefix:
        prefix = Path(qt_prefix).expanduser().resolve()
        if not (prefix / "lib/cmake/Qt6/Qt6Config.cmake").is_file():
            raise SystemExit(f"不是可用的 Qt6 前缀（缺 lib/cmake/Qt6/Qt6Config.cmake）: {prefix}")
        return prefix
    return default_qt_prefix()


def qt_version(prefix):
    qconfig = Path(prefix) / "mkspecs" / "qconfig.pri"
    if qconfig.is_file():
        for line in qconfig.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.strip().startswith("QT_VERSION"):
                return line.split("=", 1)[-1].strip()
    return ""


def default_qt_prefix():
    """本机 Qt 安装：优先环境变量与 /opt/Qt 6.5.3，再退到 ~/Qt 与 CMAKE_PREFIX_PATH。"""
    candidates = []
    for key in ("ORPI_HOST_QT", "OPI_QT_PREFIX"):
        value = os.environ.get(key)
        if value:
            candidates.append(Path(value).expanduser())
    candidates += [
        Path("/opt/Qt/6.5.3/gcc_64"),
        Path("/usr"),
        Path.home() / ".local/share/orange-pi-terminal-sdk/qt/6.5.3/gcc_64",
        Path.home() / "Qt/6.5.3/gcc_64",
    ]
    for base in (Path("/opt/Qt"), Path.home() / "Qt"):
        if base.is_dir():
            candidates += sorted(base.glob("*/gcc_64"),
                                 key=lambda p: tuple(int(x) for x in re.findall(r"\d+", p.parent.name)) or (0,),
                                 reverse=True)
    for entry in os.environ.get("CMAKE_PREFIX_PATH", "").split(os.pathsep):
        if entry:
            candidates.append(Path(entry).expanduser())
    seen = set()
    for candidate in candidates:
        key = str(candidate)
        if key in seen:
            continue
        seen.add(key)
        if not (candidate / "lib/cmake/Qt6/Qt6Config.cmake").is_file():
            continue
        version = qt_version(candidate)
        if version:
            parts = tuple(int(x) for x in re.findall(r"\d+", version)[:2])
            if parts and parts < (6, 5):
                continue
        return candidate
    return None


def bootstrap_tools():
    if str(TOOLS) not in sys.path:
        sys.path.insert(0, str(TOOLS))


def derive_public_key(private_key_path, output_path):
    try:
        from cryptography.hazmat.primitives import serialization
    except ImportError:
        raise SystemExit("需要 python 包 cryptography 才能从私钥推导公钥")
    key = serialization.load_pem_private_key(Path(private_key_path).read_bytes(), password=None)
    output_path = Path(output_path)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_bytes(key.public_key().public_bytes(
        serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo))
    output_path.chmod(0o644)
    return output_path


def ensure_dev_key(dev_key_dir):
    """本地开发密钥：只在开发机生成，不进入仓库或生产信任链。"""
    directory = Path(dev_key_dir).expanduser().resolve()
    private = directory / "private.pem"
    public = directory / "public.pem"
    if not private.is_file():
        run_command(["python3", str(TOOLS / "package_tool.py"), "keys", str(directory)])
        print(f"已生成本地开发密钥（仅本机使用，勿入库）: {directory}")
    else:
        try:
            private.chmod(0o600)
        except OSError:
            pass
        if not public.is_file():
            derive_public_key(private, public)
    if not public.is_file():
        raise SystemExit(f"missing public key for local dev key: {public}")
    return private, public


def ensure_dev_token(project, explicit=None):
    if explicit:
        return explicit
    directory = Path(project) / ".devkit"
    directory.mkdir(parents=True, exist_ok=True)
    try:
        directory.chmod(0o700)
    except OSError:
        pass
    path = directory / "dev-token"
    if path.is_file():
        existing = path.read_text(encoding="utf-8").strip()
        if existing:
            return existing
    value = "dev-" + secrets.token_hex(16)
    path.write_text(value + "\n", encoding="utf-8")
    path.chmod(0o600)
    print(f"已生成本地开发 token（仅本机离线联调，不入库）: {path}")
    return value


def _kconfig_quote(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write_dev_sdkconfig(project, module_id, token):
    """生成开发机本地 sdkconfig：不含真实 WiFi 密码，token 是本地随机开发值。"""
    directory = Path(project) / ".devkit"
    directory.mkdir(parents=True, exist_ok=True)
    try:
        directory.chmod(0o700)
    except OSError:
        pass
    path = directory / "dev-sdkconfig"
    text = (
        "# 由 module_devkit.py quickstart/firmware 生成的本地开发用 sdkconfig（勿入库）。\n"
        "# 仅用于离线开发与构建验证，不含真实 WiFi 密码/生产 token。\n"
        'CONFIG_APP_PI_DATA_SSID="PI_MODULE_NET"\n'
        'CONFIG_APP_PI_DATA_PASSWORD=""\n'
        f"CONFIG_APP_PI_DATA_INSTANCE={_kconfig_quote(f'module-{module_id}-dev')}\n"
        f"CONFIG_APP_PI_DATA_TOKEN={_kconfig_quote(token)}\n"
        "CONFIG_APP_PI_DATA_PORT=4580\n"
        f"CONFIG_APP_PI_DATA_BLE_NAME={_kconfig_quote(f'PiModule-{module_id}')}\n"
        "# BLE-only + package_transport=hotspot_lan 的真实热点包交付需在私有配置中设置\n"
        "# CONFIG_APP_PI_DATA_GATEWAY（Pi 热点网关 IPv4）；开发构建不依赖该通道。\n"
    )
    path.write_text(text, encoding="utf-8")
    path.chmod(0o600)
    print(f"已生成本地开发用 sdkconfig（仅本机离线联调，不入库）: {path}")
    return path


def find_idf_export():
    candidates = []
    env_idf = os.environ.get("IDF_PATH")
    if env_idf:
        candidates.append(Path(env_idf) / "export.sh")
    candidates += [
        Path.home() / "esp/esp-idf-5.5/export.sh",
        Path.home() / "esp/esp-idf/export.sh",
        Path("/opt/esp-idf/export.sh"),
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def _invoke_firmware_build(project, mode, firmware_package, sdkconfig, build_dir, idf_export=None):
    env = dict(os.environ, PI_MODULE_SDKCONFIG=str(Path(sdkconfig).resolve()),
               PI_MODULE_PACKAGE_DIR=str(Path(firmware_package).resolve()))
    command = [str(KIT / "firmware-build.sh"), str(Path(project).resolve()), mode,
               str(Path(build_dir).resolve())]
    export = None
    if idf_export:
        export = Path(idf_export).expanduser().resolve()
        if not export.is_file():
            raise SystemExit(f"ESP-IDF export.sh 不存在: {export}")
    elif not shutil.which("idf.py"):
        export = find_idf_export()
        if not export:
            raise SystemExit(
                "找不到 ESP-IDF：请先 source ~/esp/esp-idf-5.5/export.sh，"
                "或传 --idf-export <export.sh>；不构建固件可加 --skip-firmware")
    if export:
        shell_command = [
            "bash", "-c",
            'source "$1" >/dev/null 2>&1 || { echo "source $1 failed" >&2; exit 1; }; shift; exec "$@"',
            "bash", str(export),
        ] + command
        print(f"$ source {export} && " + " ".join(command), flush=True)
        subprocess.run(shell_command, check=True, env=env)
    else:
        run_command(command, env=env)
    bin_path = Path(build_dir) / "module_firmware.bin"
    if bin_path.is_file():
        print(f"firmware image: {bin_path}")
    return Path(build_dir)


def build_host_project(project, build_dir=None, arch="native", qt_prefix=None, toolchain=None):
    project = Path(project).expanduser().resolve()
    manifest = load_manifest(project, require_binary=False)
    arch = resolve_arch(arch)
    if arch not in manifest["host_arch"]:
        raise SystemExit(f"manifest host_arch does not allow {arch}")
    build_dir = Path(build_dir).expanduser().resolve() if build_dir else project / "build" / "host"
    command = ["cmake", "-S", str(project), "-B", str(build_dir),
               "-DMODULE_SDK_DIR=" + str(KIT / "sdk")]
    if arch == "aarch64":
        if toolchain:
            toolchain_path = Path(toolchain).expanduser().resolve()
        else:
            toolchain_path = DEFAULT_AARCH64_TOOLCHAIN
        if not toolchain_path.is_file():
            raise SystemExit(
                f"ARM64 构建需要交叉工具链，但 {toolchain_path} 不存在。\n"
                "把 SDK 三件套放到 <devkit>/dist/sdk，或设置 ORPI_QT_PREFIX / ORPI_SYSROOT，"
                "或显式传 --toolchain <file>。")
        command.append("-DCMAKE_TOOLCHAIN_FILE=" + str(toolchain_path))
    else:
        prefix = resolve_qt_prefix(qt_prefix)
        if not prefix:
            raise SystemExit(
                "未找到本机 Qt 6.5.3 开发包。用 --qt-prefix <path>、ORPI_HOST_QT 或 "
                "CMAKE_PREFIX_PATH 指定（例如 /opt/Qt/6.5.3/gcc_64）。")
        command.append("-DCMAKE_PREFIX_PATH=" + str(prefix))
    run_command(command)
    run_command(["cmake", "--build", str(build_dir), "--parallel"])
    library = build_dir / manifest["library"]
    if not library.is_file():
        raise SystemExit(f"构建完成但找不到宿主库: {library}")
    if arch == "aarch64":
        _check_no_host_rpath(library, arch)
    elf = library.read_bytes()[:20]
    machine = {"aarch64": 183, "x86_64": 62}[arch]
    if elf[:6] != b"\x7fELF\x02\x01" or int.from_bytes(elf[18:20], "little") != machine:
        raise SystemExit(f"{library} 的 ELF 架构与 --arch {arch} 不一致")
    print(f"built {library} ({arch})")
    return arch, build_dir, library


def package_sign_project(project, output=None, build_dir=None, key=None, arch="native", dev_key_dir=None):
    project = Path(project).expanduser().resolve()
    manifest = load_manifest(project, require_binary=False)
    arch = resolve_arch(arch)
    if arch not in manifest["host_arch"]:
        raise SystemExit(f"manifest host_arch does not allow {arch}")
    build_dir = Path(build_dir).expanduser().resolve() if build_dir else project / "build" / "host"
    library = build_dir / manifest["library"]
    if not library.is_file():
        raise SystemExit(f"缺少已构建的宿主库 {library}；先运行 build（--arch {arch}）")
    output = Path(output).expanduser().resolve() if output else project / "dist" / "package"
    public = None
    if key:
        key_path = Path(key).expanduser().resolve()
        if not key_path.is_file():
            raise SystemExit(f"signing key not found: {key_path}")
        print(f"使用指定私钥签名: {key_path}")
    else:
        key_dir = Path(dev_key_dir).expanduser() if dev_key_dir else project / ".devkit" / "keys"
        key_path, public = ensure_dev_key(key_dir)
        print("使用本地开发密钥签名：开发包不能直接安装到生产 Pi（除非生产 Pi 显式信任该开发公钥）；"
              "生产交付请用生产私钥重新签名")
    staging_root = Path(tempfile.mkdtemp(prefix="devkit-stage-"))
    try:
        staging = staging_root / "package"
        stage_project(project, build_dir, staging, arch)
        run_command(["python3", str(TOOLS / "package_tool.py"), "build",
                     str(staging), str(output), str(key_path), arch])
    finally:
        shutil.rmtree(staging_root, ignore_errors=True)
    print(f"signed package ready: {output}")
    if public:
        print(f"public key: {public}")
    return output, public


def verify_package_cli(package, key, module_id, arch="native"):
    package = Path(package).expanduser().resolve()
    key = Path(key).expanduser().resolve()
    arch = resolve_arch(arch)
    if not key.is_file():
        raise SystemExit(f"public key not found: {key}")
    if not 1 <= module_id <= 255:
        raise SystemExit("--module-id must be 1..255")
    run_command(["python3", str(TOOLS / "package_tool.py"), "verify",
                 str(package), str(key), str(module_id), arch])
    print(f"verified: {package} (module_id={module_id}, arch={arch})")
    return package


def prepare_firmware_package(package, target):
    source = Path(package).expanduser().resolve()
    destination = Path(target).expanduser().resolve()
    if source == destination:
        raise SystemExit("签名包目录与固件嵌入包目录不能相同")
    destination.mkdir(parents=True, exist_ok=True)
    for source_name, target_name in (("package.json", "embedded_package.json"),
                                     ("package.tar.zst", "embedded_package.tar.zst")):
        source_file = source / source_name
        if not source_file.is_file():
            raise SystemExit(f"missing signed package file: {source_file}")
        shutil.copyfile(source_file, destination / target_name)
    print(f"prepared firmware package in {destination}")
    return destination


def run_transport_frame_check():
    """运行 SDK 内 module_transport_runtime 的纯逻辑主机自检（协议帧层）。"""
    script = KIT / "sdk/esp32/components/module_transport_runtime/tests/run_host_tests.sh"
    if not script.is_file():
        raise SystemExit(f"缺少协议帧层自检脚本: {script}")
    if not shutil.which("gcc") or not shutil.which("bash"):
        raise SystemExit("协议帧层自检需要 gcc 与 bash（sudo apt install build-essential libcjson-dev）")
    cjson = any(Path(path).is_file() for path in ("/usr/include/cjson/cJSON.h", "/usr/include/cJSON.h"))
    if not cjson and not os.environ.get("CJSON_CFLAGS"):
        raise SystemExit("协议帧层自检需要 cJSON 开发头（sudo apt install libcjson-dev）")
    proc = subprocess.run(["bash", str(script)], capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        raise SystemExit("module-transport-v1 协议帧层主机自检失败")
    summary = next((line.strip() for line in proc.stdout.splitlines()
                    if line.startswith("PASS:")), "PASS")
    return f"module-transport-v1 协议帧层主机自检 {summary}（四模式/包通道/内嵌包读取器）"


def mock_project(package, key, module_id, arch="native", transport="LAN", token=None):
    """本地 mock 联调：LAN/TLS 闭环 + BLE/双模协议帧层边界说明。"""
    bootstrap_tools()
    import mock_client
    from package_tool import verify_package
    package = Path(package).expanduser().resolve()
    key = Path(key).expanduser().resolve()
    arch = resolve_arch(arch)
    if not key.is_file():
        raise SystemExit(f"public key not found: {key}")
    if transport not in TRANSPORT_MODES:
        raise SystemExit(f"unknown transport: {transport}")
    token = token or "devkit-mock-token"
    print(f"[mock] 本地回环，不连接真机；transport={transport}，mock TLS 证书按 CN={module_id} 临时生成")
    desc = verify_package(package, str(key), module_id, arch)
    print(f"[verify] 本地验签通过: package_id={desc.get('package_id')} arch={desc.get('arch')} "
          f"sha256={desc.get('sha256')}")
    if transport in ("LAN", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST"):
        result = mock_client.run_lan_loopback(package, module_id=module_id, token=token,
                                              arch=arch, public_key=None)
        print(f"[mock-lan] TLS 指纹固定与 CN=module_id 通过: pin={result['pin']}")
        for check in result["checks"]:
            print(f"  ok {check}")
        if transport != "LAN":
            print(f"[mock-lan] 以上只验证 {transport} 的 LAN lane；BLE lane 未用本地 mock 验证")
    else:
        print("[mock-lan] BLE-only 不执行 LAN/TLS 业务闭环（WiFi 只用于临时配对/热点包）")
    if transport in ("BLE", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST"):
        summary = run_transport_frame_check()
        print(f"[mock-frame] {summary}")
        print("[boundary] 本地 mock 只覆盖协议帧/包通道/签名与包读取；真实 BLE GATT、SMP 加密、"
              "BlueZ 配对与 0xB1 挑战应答必须由真机验收")
    else:
        print("[boundary] 本地 mock 覆盖 LAN/TLS + session_open/package_get/data 闭环；"
              "不连接真实 Pi、ESP32 或生产网络")
    return desc


def firmware_project(project, mode="LAN", package=None, sdkconfig=None, token=None,
                     idf_export=None, build_dir=None):
    project = Path(project).expanduser().resolve()
    if mode not in TRANSPORT_MODES:
        raise SystemExit(f"unknown firmware mode: {mode}")
    manifest = load_manifest(project, require_binary=False)
    package_dir = Path(package).expanduser().resolve() if package else project / "dist" / "package"
    if not (package_dir / "package.json").is_file() or not (package_dir / "package.tar.zst").is_file():
        raise SystemExit(f"缺少签名包 {package_dir}（先运行 package-sign）")
    try:
        descriptor = json.loads((package_dir / "package.json").read_text(encoding="utf-8")).get("descriptor", {})
        if descriptor.get("arch") != "aarch64":
            print(f"警告：嵌入包架构为 {descriptor.get('arch')}（仅离线开发/编译验证）；"
                  "真实 Pi 固件必须嵌入 --arch aarch64 的签名包")
    except (OSError, ValueError):
        pass
    if sdkconfig:
        sdkconfig_path = Path(sdkconfig).expanduser().resolve()
        if not sdkconfig_path.is_file():
            raise SystemExit(f"sdkconfig not found: {sdkconfig_path}")
        print(f"使用指定 sdkconfig: {sdkconfig_path}")
    else:
        resolved_token = ensure_dev_token(project, token)
        sdkconfig_path = write_dev_sdkconfig(project, manifest["module_id"], resolved_token)
    firmware_package = prepare_firmware_package(package_dir, project / "dist" / "firmware-package")
    build_dir = (Path(build_dir).expanduser().resolve() if build_dir
                 else project / "build" / f"firmware-{mode.lower()}")
    return _invoke_firmware_build(project, mode, firmware_package, sdkconfig_path,
                                 build_dir, idf_export)


def release_project(project, output, key, arch, toolchain=None, firmware_mode=None,
                    sdkconfig=None, qt_prefix=None):
    project, output = Path(project).resolve(), Path(output).resolve()
    manifest = load_manifest(project, require_binary=False)
    arch = resolve_arch(arch)
    if arch not in manifest["host_arch"]:
        raise SystemExit(f"manifest host_arch does not allow {arch}")
    if firmware_mode and not sdkconfig:
        raise SystemExit("--sdkconfig is required with --firmware-mode")
    key_path = Path(key).expanduser().resolve()
    if not key_path.is_file():
        raise SystemExit(f"signing key not found: {key_path}")
    build = output / "host-build"
    build_host_project(project, build, arch, qt_prefix, toolchain)
    package_folder = output / "package"
    stage_project(project, build, package_folder, arch)
    signed = output / "signed-package"
    run_command(["python3", str(TOOLS / "package_tool.py"), "build",
                 str(package_folder), str(signed), str(key_path), arch])
    firmware_package = prepare_firmware_package(signed, output / "firmware-package")
    if firmware_mode:
        if firmware_mode not in TRANSPORT_MODES:
            raise SystemExit(f"unknown firmware mode: {firmware_mode}")
        _invoke_firmware_build(project, firmware_mode, firmware_package,
                               Path(sdkconfig).expanduser().resolve(),
                               output / ("firmware-" + firmware_mode.lower()))
    print(f"release ready: {output}")


def _quickstart_ask(prompt, default=None, choices=None):
    if not sys.stdin.isatty():
        raise SystemExit(f"非交互环境缺少参数：{prompt}；请提供对应 CLI 参数或加 --non-interactive")
    suffix = ""
    if default is not None:
        suffix += f" [{default}]"
    if choices:
        suffix += "（可选：" + "/".join(choices) + "）"
    while True:
        answer = input(f"{prompt}{suffix}: ").strip()
        if not answer and default is not None:
            answer = str(default)
        if not answer:
            continue
        if choices and answer not in choices:
            print("输入无效，可选值：" + "/".join(choices))
            continue
        return answer


def _quickstart_stop(step, project, transport):
    index = QUICKSTART_STEPS.index(step)
    print(f"\n已停在 quickstart 步骤 `{step}`（工程 {project}，模式 {transport}）。")
    if index + 1 < len(QUICKSTART_STEPS):
        print(f"下一步：继续运行 quickstart（去掉 --stop-after，或把 --stop-after 设为更后的步骤），"
              f"或单独执行 `{QUICKSTART_STEPS[index + 1]}` 步骤。")


def quickstart_project(project=None, module_id=None, name=None, transport=None,
                       arch="native", qt_prefix=None, sdkconfig=None, key=None,
                       public_key=None, token=None, dev_key_dir=None, idf_export=None,
                       skip_firmware=False, non_interactive=False, stop_after=None):
    print("== module-devkit quickstart：无 Pi 全流程 ==", flush=True)
    if stop_after is not None and stop_after not in QUICKSTART_STEPS:
        raise SystemExit("--stop-after must be one of: " + ", ".join(QUICKSTART_STEPS))
    if not project:
        if non_interactive:
            raise SystemExit("非交互模式必须提供工程目录位置参数")
        project = _quickstart_ask("工程目录", default=str(Path.cwd() / "my-module"))
    project = Path(project).expanduser().resolve()
    existing = project.exists() and any(project.iterdir())
    if existing and not (project / "manifest.json").is_file():
        raise SystemExit(f"目标目录非空且不是模块工程（缺 manifest.json）: {project}")
    if existing:
        manifest = load_manifest(project, require_binary=False)
        if module_id is not None and module_id != manifest["module_id"]:
            raise SystemExit(f"已有工程 module_id={manifest['module_id']} 与 --module-id {module_id} 不一致")
        module_id = manifest["module_id"]
        name = manifest.get("name", name)
    else:
        if module_id is None:
            if non_interactive:
                raise SystemExit("新建工程需要 --module-id（1..255）")
            while True:
                raw = _quickstart_ask("module_id (1..255)")
                if raw.isdigit() and 1 <= int(raw) <= 255:
                    module_id = int(raw)
                    break
                print("module_id 必须是 1..255 的整数")
        if not 1 <= module_id <= 255:
            raise SystemExit("--module-id must be 1..255")
        if not name:
            if non_interactive:
                raise SystemExit("新建工程需要 --name")
            name = _quickstart_ask("模块名称")
        if not name:
            raise SystemExit("模块名称不能为空")
    if transport is None:
        if non_interactive:
            transport = "LAN"
        else:
            transport = _quickstart_ask("传输模式", default="LAN", choices=TRANSPORT_MODES)
    if transport not in TRANSPORT_MODES:
        raise SystemExit("--transport must be one of: " + ", ".join(TRANSPORT_MODES))
    arch = resolve_arch(arch)
    stop_after = stop_after or QUICKSTART_STEPS[-1]

    def should(step):
        return QUICKSTART_STEPS.index(step) <= QUICKSTART_STEPS.index(stop_after)

    def banner(step, description):
        print(f"\n[{QUICKSTART_STEPS.index(step) + 1}/{len(QUICKSTART_STEPS)}] "
              f"{step} — {description}", flush=True)

    print(f"工程: {project}\n模块: {name} (id {module_id})\n传输模式: {transport}\n宿主架构: {arch}")

    if should("init"):
        banner("init", "初始化模块工程")
        if existing:
            print(f"工程已存在，跳过 init: {project}")
        else:
            init_project(project, module_id, name)
        if stop_after == "init":
            _quickstart_stop("init", project, transport)
            return

    if should("validate"):
        banner("validate", "校验 manifest / data_schema / QML 入口（schema check）")
        manifest = load_manifest(project, require_binary=False)
        print(f"validate ok: id={manifest['id']} module_id={manifest['module_id']} "
              f"host_arch={manifest['host_arch']}")
        schema_check(project)
        print("说明：模板 QML 使用动态记录名 sampleRecord，schema check 会给出一条静态分析 WARN；"
              "宿主运行时 DataSchema 仍是最终防线")
        if stop_after == "validate":
            _quickstart_stop("validate", project, transport)
            return

    if should("test"):
        banner("test", "离屏运行 ABI/manifest/data_schema/业务逻辑测试")
        test_project(project, qt_prefix)
        print("offline tests passed")
        if stop_after == "test":
            _quickstart_stop("test", project, transport)
            return

    build_dir = project / "build" / "host"
    package_dir = project / "dist" / "package"
    public_path = Path(public_key).expanduser().resolve() if public_key else None
    key_path = Path(key).expanduser().resolve() if key else None

    if should("build"):
        banner("build", "构建宿主插件 .so")
        _, build_dir, library = build_host_project(project, build_dir, arch, qt_prefix)
        print(f"host library: {library}")
        if stop_after == "build":
            _quickstart_stop("build", project, transport)
            return

    if should("package-sign"):
        banner("package-sign", "用本地开发密钥签名模块包")
        package_dir, dev_public = package_sign_project(
            project, package_dir, build_dir, key_path, arch, dev_key_dir)
        if public_path is None:
            if key_path is not None:
                public_path = derive_public_key(key_path, project / ".devkit" / "keys" / "public-from-private.pem")
            else:
                public_path = dev_public
        if stop_after == "package-sign":
            _quickstart_stop("package-sign", project, transport)
            return

    if public_path is None or not public_path.is_file():
        raise SystemExit("缺少验签公钥；请确认 package-sign 已完成或传 --public-key")

    if should("verify"):
        banner("verify", "本地离线验签（签名/摘要/解包/manifest/ELF 架构）")
        verify_package_cli(package_dir, public_path, module_id, arch)
        if stop_after == "verify":
            _quickstart_stop("verify", project, transport)
            return

    if should("mock"):
        banner("mock", f"本地 mock 联调（{transport}）")
        if token is None:
            if sdkconfig:
                token = "dev-mock-" + secrets.token_hex(8)
            else:
                token = ensure_dev_token(project)
        mock_project(package_dir, public_path, module_id, arch, transport, token)
        if stop_after == "mock":
            _quickstart_stop("mock", project, transport)
            return

    if should("firmware"):
        banner("firmware", f"ESP32-S3 固件构建（{transport}）")
        if skip_firmware:
            print("已按 --skip-firmware 跳过固件构建；需要时去掉该参数重跑，或单独执行 firmware 子命令")
        else:
            if sdkconfig:
                sdkconfig_path = Path(sdkconfig).expanduser().resolve()
                if not sdkconfig_path.is_file():
                    raise SystemExit(f"sdkconfig not found: {sdkconfig_path}")
            else:
                if token is None:
                    token = ensure_dev_token(project)
                sdkconfig_path = write_dev_sdkconfig(project, module_id, token)
            firmware_project(project, transport, package_dir, sdkconfig_path, token,
                             idf_export, project / "build" / f"firmware-{transport.lower()}")
            if arch != "aarch64":
                print(f"警告：本次固件嵌入的是 {arch} 开发包，只验证编译链；"
                      "生产 Pi 固件必须用 --arch aarch64 重新构建主机包并构建固件")

    print("\n== quickstart 完成 ==")
    print(f"工程目录: {project}")
    print(f"签名包: {package_dir}")
    print(f"验签公钥: {public_path}")
    print(f"传输模式: {transport} | 宿主架构: {arch}")
    print("下一步（真机/生产交付）:")
    print("  1. 按 module-devkit/docs/PHYSICAL-PI-TEST.md 在真实 Pi 上验收；本地 mock 不是真机结果。")
    print("  2. 本地开发密钥签出的包不能直接装生产 Pi（除非显式配置该开发公钥）；"
          "生产交付用生产私钥重新签名并 verify。")
    if arch != "aarch64":
        print("  3. 生产 Pi 主机插件/固件需用 --arch aarch64（配合 aarch64 Qt 6.5.3 SDK）重新构建。")
    if transport != "LAN":
        print("  4. BLE/双模的真实 BlueZ/GATT/SMP 配对与挑战应答需真机验收；"
              "本地 mock 只覆盖构建/签名/协议帧层（双模额外覆盖 LAN lane 闭环）。")
    print("如需只重跑某一步：单独调用 build / package-sign / verify / mock / firmware 子命令。")
    return package_dir


def test_project(project, qt_prefix=None):
    """离屏验收：主机插件构建 + ctest（ABI/manifest/data_schema + QML 加载）。"""
    project = Path(project).resolve()
    manifest = project / "manifest.json"
    if manifest.is_file() and "@MODULE_ID@" in manifest.read_text(encoding="utf-8"):
        raise SystemExit("template 还不能直接测试：先用 module_devkit.py init 生成模块工程")
    build = project / "build-test"
    prefix = resolve_qt_prefix(qt_prefix) if qt_prefix else default_qt_prefix()
    if not prefix:
        print("[info] 未探测到本机 Qt 6.5.3；交给 CMake 查找（可用 --qt-prefix 指定）")
    command = ["cmake", "-S", str(project), "-B", str(build),
               "-DMODULE_SDK_DIR=" + str(KIT / "sdk"), "-DMODULE_TESTING=ON"]
    if prefix:
        command.append("-DCMAKE_PREFIX_PATH=" + str(prefix))
    subprocess.run(command, check=True)
    subprocess.run(["cmake", "--build", str(build), "--parallel"], check=True)
    subprocess.run(["ctest", "--test-dir", str(build), "--output-on-failure"], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    init = sub.add_parser("init", help="create a minimal C++ module")
    init.add_argument("destination"); init.add_argument("--module-id", type=int, required=True); init.add_argument("--name", required=True)
    check = sub.add_parser("validate", help="validate manifest and referenced files")
    check.add_argument("folder")
    check.add_argument("--require-binary", action="store_true", help="also require the built shared library")
    pack = sub.add_parser("package", help="build a signed package using package_tool.py")
    pack.add_argument("folder"); pack.add_argument("output"); pack.add_argument("key"); pack.add_argument("--arch", default="aarch64")
    embed = sub.add_parser("prepare-firmware", help="copy a signed host package for ESP embedding")
    embed.add_argument("package"); embed.add_argument("firmware_dir")
    sub.add_parser("doctor", help="check host-side SDK tools / Qt / IDF / cross toolchain")
    stage = sub.add_parser("stage", help="collect library + all QML resources for separate signing")
    stage.add_argument("project"); stage.add_argument("build"); stage.add_argument("output")
    stage.add_argument("--arch", choices=("aarch64", "x86_64", "arm64"), required=True)

    qs = sub.add_parser(
        "quickstart",
        help="无 Pi 全流程：init→validate/schema→test→build→package-sign→verify→mock→firmware")
    qs.add_argument("project", nargs="?")
    qs.add_argument("--module-id", type=int)
    qs.add_argument("--name")
    qs.add_argument("--transport", choices=TRANSPORT_MODES,
                    help="传输模式，默认 LAN（交互模式会询问）")
    qs.add_argument("--arch", default="native", choices=("native", "x86_64", "aarch64", "arm64"))
    qs.add_argument("--qt-prefix")
    qs.add_argument("--sdkconfig", help="私有 sdkconfig；不给则自动生成本地开发用 sdkconfig")
    qs.add_argument("--key", help="自定义签名私钥；默认自动生成本地开发密钥")
    qs.add_argument("--public-key", help="自定义验签公钥；默认使用开发公钥或从 --key 推导")
    qs.add_argument("--token", help="本地开发/mock token；默认自动生成（不入库）")
    qs.add_argument("--dev-key-dir", help="开发密钥目录，默认 <project>/.devkit/keys")
    qs.add_argument("--idf-export", help="ESP-IDF export.sh 路径；默认自动探测")
    qs.add_argument("--skip-firmware", action="store_true", help="跳过固件构建")
    qs.add_argument("--non-interactive", action="store_true", help="不提问，缺参数直接报错")
    qs.add_argument("--stop-after", choices=QUICKSTART_STEPS, help="执行到指定步骤后停止")

    build_p = sub.add_parser("build", help="构建宿主插件 .so（native 或 aarch64 交叉）")
    build_p.add_argument("project")
    build_p.add_argument("--arch", default="native", choices=("native", "x86_64", "aarch64", "arm64"))
    build_p.add_argument("--build-dir", help="默认 <project>/build/host")
    build_p.add_argument("--qt-prefix", help="本机 Qt 6.5.3 前缀（native 构建）")
    build_p.add_argument("--toolchain", help="aarch64 工具链文件（默认 devkit 自带）")

    sign_p = sub.add_parser(
        "package-sign",
        help="基于构建产物与本地开发密钥签名模块包（默认自动生成开发密钥）")
    sign_p.add_argument("project")
    sign_p.add_argument("--output", help="签名包输出目录，默认 <project>/dist/package")
    sign_p.add_argument("--build-dir", help="宿主构建目录，默认 <project>/build/host")
    sign_p.add_argument("--key", help="签名私钥；默认使用 <project>/.devkit/keys 本地开发密钥")
    sign_p.add_argument("--dev-key-dir", help="本地开发密钥目录")
    sign_p.add_argument("--arch", default="native", choices=("native", "x86_64", "aarch64", "arm64"))

    verify_p = sub.add_parser("verify", help="本地离线验签：签名/摘要/解包/manifest/ELF 架构")
    verify_p.add_argument("package")
    verify_p.add_argument("--key", required=True, help="验签公钥（PEM）")
    verify_p.add_argument("--module-id", type=int, required=True)
    verify_p.add_argument("--arch", default="native", choices=("native", "x86_64", "aarch64", "arm64"))

    mock_p = sub.add_parser(
        "mock",
        help="本地 mock 联调：LAN 走 TLS+session_open/package_get/data；BLE/双模覆盖协议帧层")
    mock_p.add_argument("package")
    mock_p.add_argument("--key", required=True, help="本地验签公钥（PEM）")
    mock_p.add_argument("--module-id", type=int, required=True)
    mock_p.add_argument("--arch", default="native", choices=("native", "x86_64", "aarch64", "arm64"))
    mock_p.add_argument("--transport", default="LAN", choices=TRANSPORT_MODES)
    mock_p.add_argument("--token", help="mock session token（仅本机回环）")

    fw_p = sub.add_parser("firmware", help="构建指定传输模式的 ESP32-S3 固件（不烧录）")
    fw_p.add_argument("project")
    fw_p.add_argument("--mode", default="LAN", choices=TRANSPORT_MODES)
    fw_p.add_argument("--package", help="签名包目录，默认 <project>/dist/package")
    fw_p.add_argument("--sdkconfig", help="私有 sdkconfig；不给则生成本地开发用 sdkconfig")
    fw_p.add_argument("--token", help="开发用 token（仅生成开发 sdkconfig 时使用）")
    fw_p.add_argument("--idf-export", help="ESP-IDF export.sh 路径；默认自动探测")
    fw_p.add_argument("--build-dir", help="默认 <project>/build/firmware-<mode>")

    test = sub.add_parser("test", help="build and run a module's offline tests")
    test.add_argument("project"); test.add_argument("--qt-prefix")
    release = sub.add_parser("release", help="build host package and optionally ESP32 firmware")
    release.add_argument("project"); release.add_argument("output"); release.add_argument("key")
    release.add_argument("--arch", default="native"); release.add_argument("--toolchain")
    release.add_argument("--firmware-mode", choices=TRANSPORT_MODES)
    release.add_argument("--sdkconfig"); release.add_argument("--qt-prefix")
    schema = sub.add_parser("schema", help="data_schema draft/check/migrate")
    schema_sub = schema.add_subparsers(dest="schema_command", required=True)
    schema_init_p = schema_sub.add_parser(
        "init", help="generate a minimal data_schema draft from the host legacy field table + source scan")
    schema_init_p.add_argument("folder")
    schema_check_p = schema_sub.add_parser(
        "check", help="validate manifest data_schema with the host rules, then compare against append calls")
    schema_check_p.add_argument("folder")
    schema_check_p.add_argument("--strict", action="store_true",
                                help="fail when a dynamic payload/key cannot be verified statically")
    schema_check_p.add_argument("--ci", action="store_true",
                                help="CI gate: same verdict as --strict but one summary line instead of "
                                     "per-site [WARN]; exits 0 when the module is clean")
    schema_migrate_p = schema_sub.add_parser(
        "migrate", help="add missing records/fields only; --force prints the impact diff and writes nothing")
    schema_migrate_p.add_argument("folder")
    schema_migrate_p.add_argument("--to", type=int, required=True)
    schema_migrate_p.add_argument(
        "--force", action="store_true",
        help="print the impact diff of removed/changed fields without modifying manifest")
    args = parser.parse_args()
    if args.command == "schema":
        if args.schema_command == "init": schema_init(args.folder)
        elif args.schema_command == "check": schema_check(args.folder, args.strict, args.ci)
        elif args.schema_command == "migrate": schema_migrate(args.folder, args.to, args.force)
        return
    if args.command == "stage":
        stage_project(args.project, args.build, args.output, args.arch)
        return
    if args.command == "test":
        test_project(args.project, args.qt_prefix)
        return
    if args.command == "doctor":
        raise SystemExit(1 if doctor() else 0)
    if args.command == "quickstart":
        quickstart_project(args.project, args.module_id, args.name, args.transport,
                           args.arch, args.qt_prefix, args.sdkconfig, args.key,
                           args.public_key, args.token, args.dev_key_dir,
                           args.idf_export, args.skip_firmware, args.non_interactive,
                           args.stop_after)
        return
    if args.command == "build":
        build_host_project(args.project, args.build_dir, args.arch, args.qt_prefix, args.toolchain)
        return
    if args.command == "package-sign":
        package_sign_project(args.project, args.output, args.build_dir, args.key,
                             args.arch, args.dev_key_dir)
        return
    if args.command == "verify":
        verify_package_cli(args.package, args.key, args.module_id, args.arch)
        return
    if args.command == "mock":
        mock_project(args.package, args.key, args.module_id, args.arch,
                     args.transport, args.token)
        return
    if args.command == "firmware":
        firmware_project(args.project, args.mode, args.package, args.sdkconfig,
                         args.token, args.idf_export, args.build_dir)
        return
    if args.command == "release":
        release_project(args.project, args.output, args.key, args.arch, args.toolchain,
                        args.firmware_mode, args.sdkconfig, args.qt_prefix)
        return
    if args.command == "init": init_project(args.destination, args.module_id, args.name); return
    if args.command == "prepare-firmware":
        prepare_firmware_package(args.package, args.firmware_dir)
        return
    manifest = load_manifest(args.folder, require_binary=getattr(args, "require_binary", False) or args.command == "package")
    if args.command == "validate": print(json.dumps(manifest, ensure_ascii=False, indent=2)); return
    tool = KIT / "tools" / "package_tool.py"
    subprocess.run(["python3", str(tool), "build", args.folder, args.output, args.key, args.arch], check=True)

if __name__ == "__main__": main()

#!/usr/bin/env python3
"""Create and validate host modules without loading native code.

This is intentionally a thin developer-facing wrapper around the repository's
existing C ABI and package_tool.py. It never flashes hardware or installs a
module into a running terminal.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import platform
from pathlib import Path

KIT = Path(__file__).resolve().parent
ROOT = KIT.parent
TEMPLATE = KIT / "template"
REQUIRED = ("id", "name", "version", "module_id", "package_id", "package_version",
            "host_arch", "library", "qml_page", "abi_version", "min_host_api",
            "qt_major", "unload_contract")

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
        if value.get("min_host_api", 0) < 3:
            raise SystemExit("min_host_api must be >= 3 for v3 modules")
    if require_data_schema:
        schema = value.get("data_schema")
        if not isinstance(schema, dict) or schema.get("version") != 1 or not isinstance(schema.get("records"), dict):
            raise SystemExit("MANIFEST_SCHEMA_MISSING: data_schema.version=1 and records are required")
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
    schema check 打印 [WARN]；--strict 下按失败处理。宿主运行时
    DataSchema::validateRecord 仍是最终防线。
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
    result = scan_sources(project)
    records = {}
    for record, fields in sorted(result.records.items()):
        if not fields:
            continue
        kind = record.split(".", 1)[0]
        # 扫到的字段全部写进草稿：推断不出类型的用 string 占位，避免
        # "init 之后 check 立即失败"（v19 修复）。
        records[record] = {
            "kind": kind,
            "label": record,
            "retention_days": 365,
            "fields": {name: {"type": (typ or "string"), "required": False}
                       for name, typ in sorted(fields.items())},
        }
    return {"version": 1, "records": records, "kv_keys": []}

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
    print(f"data_schema draft written: {len(draft['records'])} records")

def schema_check(project, strict=False):
    project = Path(project).resolve()
    manifest = load_manifest(project, require_binary=False, require_v3=False, require_data_schema=False)
    schema = manifest.get("data_schema")
    if not isinstance(schema, dict):
        raise SystemExit("MANIFEST_SCHEMA_MISSING: manifest has no data_schema")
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
    for issue in result.issues:
        print(f"[WARN] {issue.path}:{issue.line}: {issue.message}", file=sys.stderr)
    if problems:
        for problem in problems:
            print(f"[FAIL] {problem}", file=sys.stderr)
        raise SystemExit(1)
    if strict and result.issues:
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
        print("[impact] --force apply:")
        for item in removed:
            print("  -", item)
        for record, field, old, new in changed:
            print(f"  ~ {record}.{field}: {old} -> {new}")
        for record, fields in found.items():
            declared_fields = schema["records"][record]["fields"]
            for field in list(set(declared_fields) - set(fields)):
                del declared_fields[field]
            for field, kind in fields.items():
                if kind is not None and field in declared_fields:
                    declared_fields[field]["type"] = kind

    schema["version"] = 1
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
    for source in TEMPLATE.rglob("*"):
        if source.is_file():
            target = destination / source.relative_to(TEMPLATE)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(source.read_text(encoding="utf-8").replace("@MODULE_ID@", str(module_id)).replace("@MODULE_NAME@", name), encoding="utf-8")
    print(f"created {destination}")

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

def release_project(project, output, key, arch, toolchain=None, firmware_mode=None, sdkconfig=None):
    project, output = Path(project).resolve(), Path(output).resolve()
    manifest = load_manifest(project, require_binary=False)
    if arch == "native":
        arch = "aarch64" if platform.machine() in ("aarch64", "arm64") else "x86_64"
    if arch not in ("aarch64", "x86_64"):
        raise SystemExit("--arch must be native, aarch64, or x86_64")
    if arch not in manifest["host_arch"] and not (arch == "aarch64" and "arm64" in manifest["host_arch"]):
        raise SystemExit(f"manifest host_arch does not allow {arch}")
    if arch == "aarch64" and not toolchain:
        raise SystemExit("ARM64 release requires --toolchain; refusing to package a native host library")
    build = output / "host-build"
    command = ["cmake", "-S", str(project), "-B", str(build), "-DMODULE_SDK_DIR=" + str(KIT / "sdk")]
    if toolchain: command.append("-DCMAKE_TOOLCHAIN_FILE=" + str(Path(toolchain).resolve()))
    subprocess.run(command, check=True)
    subprocess.run(["cmake", "--build", str(build), "--parallel"], check=True)
    package_folder = output / "package"
    stage_project(project, build, package_folder, arch)
    signed = output / "signed-package"
    subprocess.run(["python3", str(KIT / "tools" / "package_tool.py"), "build",
                    str(package_folder), str(signed), str(Path(key).resolve()), arch], check=True)
    firmware_package = output / "firmware-package"
    subprocess.run(["python3", str(KIT / "module_devkit.py"), "prepare-firmware",
                    str(signed), str(firmware_package)], check=True)
    if firmware_mode:
        if not sdkconfig: raise SystemExit("--sdkconfig is required with --firmware-mode")
        env = dict(__import__("os").environ, PI_MODULE_SDKCONFIG=str(Path(sdkconfig).resolve()),
                   PI_MODULE_PACKAGE_DIR=str(firmware_package))
        subprocess.run([str(KIT / "firmware-build.sh"), str(project), firmware_mode,
                        str(output / ("firmware-" + firmware_mode.lower())),], env=env, check=True)
    print(f"release ready: {output}")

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
    sub.add_parser("doctor", help="check host-side SDK tools")
    stage = sub.add_parser("stage", help="collect library + all QML resources for separate signing")
    stage.add_argument("project"); stage.add_argument("build"); stage.add_argument("output")
    stage.add_argument("--arch", choices=("aarch64", "x86_64", "arm64"), required=True)
    release = sub.add_parser("release", help="build host package and optionally ESP32 firmware")
    release.add_argument("project"); release.add_argument("output"); release.add_argument("key")
    release.add_argument("--arch", default="native"); release.add_argument("--toolchain")
    release.add_argument("--firmware-mode", choices=("BLE", "LAN")); release.add_argument("--sdkconfig")
    schema = sub.add_parser("schema", help="data_schema draft/check/migrate")
    schema_sub = schema.add_subparsers(dest="schema_command", required=True)
    schema_init_p = schema_sub.add_parser("init", help="generate data_schema draft from append calls")
    schema_init_p.add_argument("folder")
    schema_check_p = schema_sub.add_parser("check", help="check manifest against append calls")
    schema_check_p.add_argument("folder")
    schema_check_p.add_argument("--strict", action="store_true",
                                help="fail when a dynamic payload/key cannot be verified statically")
    schema_migrate_p = schema_sub.add_parser("migrate", help="add missing fields (add-only)")
    schema_migrate_p.add_argument("folder")
    schema_migrate_p.add_argument("--to", type=int, required=True)
    schema_migrate_p.add_argument("--force", action="store_true", help="reserved for delete/rename")
    args = parser.parse_args()
    if args.command == "schema":
        if args.schema_command == "init": schema_init(args.folder)
        elif args.schema_command == "check": schema_check(args.folder, args.strict)
        elif args.schema_command == "migrate": schema_migrate(args.folder, args.to, args.force)
        return
    if args.command == "stage":
        stage_project(args.project, args.build, args.output, args.arch)
        return
    if args.command == "doctor":
        checks = [("python3", ["python3", "--version"]), ("cmake", ["cmake", "--version"]),
                  ("c++", ["c++", "--version"]), ("zstd", ["zstd", "--version"])]
        failed = False
        for name, command in checks:
            try: subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
            except (OSError, subprocess.CalledProcessError): print(f"MISSING {name}"); failed = True
            else: print(f"OK      {name}")
        try: import cryptography  # noqa: F401
        except ImportError: print("MISSING python package cryptography"); failed = True
        else: print("OK      python package cryptography")
        try: subprocess.run(["idf.py", "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        except (OSError, subprocess.CalledProcessError): print("INFO    idf.py (required only for firmware builds)")
        else: print("OK      idf.py")
        raise SystemExit(1 if failed else 0)
    if args.command == "release":
        release_project(args.project, args.output, args.key, args.arch, args.toolchain,
                        args.firmware_mode, args.sdkconfig)
        return
    if args.command == "init": init_project(args.destination, args.module_id, args.name); return
    if args.command == "prepare-firmware":
        source, target = Path(args.package), Path(args.firmware_dir)
        target.mkdir(parents=True, exist_ok=True)
        for source_name, target_name in (("package.json", "embedded_package.json"), ("package.tar.zst", "embedded_package.tar.zst")):
            source_file = source / source_name
            if not source_file.is_file(): raise SystemExit(f"missing signed package file: {source_file}")
            shutil.copyfile(source_file, target / target_name)
        print(f"prepared firmware package in {target}")
        return
    manifest = load_manifest(args.folder, require_binary=getattr(args, "require_binary", False) or args.command == "package")
    if args.command == "validate": print(json.dumps(manifest, ensure_ascii=False, indent=2)); return
    tool = KIT / "tools" / "package_tool.py"
    subprocess.run(["python3", str(tool), "build", args.folder, args.output, args.key, args.arch], check=True)

if __name__ == "__main__": main()

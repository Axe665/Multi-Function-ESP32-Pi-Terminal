#!/usr/bin/env python3
"""CTest entry point for module-devkit schema init/check/migrate."""
from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "module-devkit" / "module_devkit.py"


def run(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, str(TOOL), *args],
                          text=True, capture_output=True, cwd=ROOT)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="orpi-schema-") as temp:
        project = Path(temp) / "demo"
        project.mkdir()
        shutil.copytree(ROOT / "module-devkit" / "template" / "qml", project / "qml")
        template = (ROOT / "module-devkit" / "template" / "manifest.json").read_text()
        template = template.replace("@MODULE_ID@", "200").replace("@MODULE_NAME@", "demo")
        manifest = json.loads(template)
        manifest["module_id"] = 200
        manifest["id"] = "module.200"
        manifest["name"] = "demo"
        manifest["package_id"] = "module.200-0.1.0"
        # Simulate a pre-v3 project: schema init must be able to add the block.
        manifest.pop("data_schema", None)
        manifest.pop("platform_api", None)
        manifest.pop("network_api", None)
        manifest.pop("file_api", None)
        manifest["min_host_api"] = 1
        (project / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2))

        source = project / "module.cpp"
        source.write_text(
            'extern "C" void demo() {\n'
            '  const payload = { "systolic": 120, "diastolic": 80 };\n'
            '  appData.append("measurement.blood_pressure", payload);\n'
            '}\n')

        init = run("schema", "init", str(project))
        if init.returncode != 0:
            print(init.stdout + init.stderr, file=sys.stderr)
            return 1
        schema = json.loads((project / "manifest.json").read_text())["data_schema"]
        if "measurement.blood_pressure" not in schema["records"]:
            print("schema init did not emit the record", file=sys.stderr)
            return 1
        if schema["records"]["measurement.blood_pressure"]["fields"]["systolic"]["type"] != "int":
            print("schema init inferred wrong type", file=sys.stderr)
            return 1

        if run("schema", "check", str(project)).returncode != 0:
            print("schema check failed on a valid draft", file=sys.stderr)
            return 1

        source.write_text(
            'extern "C" void demo() {\n'
            '  const payload = { "systolic": 120, "diastolic": 80 };\n'
            '  payload.pulse = 70;\n'
            '  appData.append("measurement.blood_pressure", payload);\n'
            '}\n')
        if run("schema", "check", str(project)).returncode == 0:
            print("schema check accepted an undeclared field", file=sys.stderr)
            return 1

        migrate = run("schema", "migrate", str(project), "--to", "1")
        if migrate.returncode != 0:
            print(migrate.stdout + migrate.stderr, file=sys.stderr)
            return 1
        upgraded = json.loads((project / "manifest.json").read_text())["data_schema"]
        if "pulse" not in upgraded["records"]["measurement.blood_pressure"]["fields"]:
            print("schema migrate did not add the field", file=sys.stderr)
            return 1
        if run("schema", "check", str(project)).returncode != 0:
            print("schema check failed after add-only migrate", file=sys.stderr)
            return 1

        # 删字段：默认拒绝；--force 打印影响面并执行。
        source.write_text(
            'extern "C" void demo() {\n'
            '  const payload = { "systolic": 120, "diastolic": 80 };\n'
            '  appData.append("measurement.blood_pressure", payload);\n'
            '}\n')
        refused = run("schema", "migrate", str(project), "--to", "1")
        if refused.returncode == 0 or "pulse" not in refused.stderr:
            print("migrate without --force accepted a field removal", file=sys.stderr)
            return 1
        forced = run("schema", "migrate", str(project), "--to", "1", "--force")
        if forced.returncode != 0 or "pulse" not in forced.stdout:
            print(forced.stdout + forced.stderr, file=sys.stderr)
            return 1
        final = json.loads((project / "manifest.json").read_text())["data_schema"]
        if "pulse" in final["records"]["measurement.blood_pressure"]["fields"]:
            print("--force did not remove the field", file=sys.stderr)
            return 1

        # 函数返回对象 + 展开：不能再因为 payload 不是直接字面量就漏报。
        source.write_text(
            'function buildPayload() {\n'
            '  const base = { "systolic": 120, "diastolic": 80 };\n'
            '  return { ...base, "pulse": 70 };\n'
            '}\n'
            'extern "C" void demo() {\n'
            '  appData.append("measurement.blood_pressure", buildPayload());\n'
            '}\n')
        undeclared = run("schema", "check", str(project))
        if undeclared.returncode == 0 or "pulse" not in undeclared.stderr:
            print(undeclared.stdout + undeclared.stderr, file=sys.stderr)
            print("schema check missed a field returned by a function", file=sys.stderr)
            return 1

        source.write_text(
            'function buildPayload() {\n'
            '  const base = { "systolic": 120, "diastolic": 80 };\n'
            '  return { ...base };\n'
            '}\n'
            'extern "C" void demo() {\n'
            '  appData.append("measurement.blood_pressure", buildPayload());\n'
            '}\n')
        built = run("schema", "check", str(project), "--strict")
        if built.returncode != 0:
            print(built.stdout + built.stderr, file=sys.stderr)
            print("schema check failed on a function-returned payload", file=sys.stderr)
            return 1

        # C++ 侧：QJsonObject 变量 + QStringLiteral 键 + appData.append。
        source.write_text(
            'extern "C" void demo() {\n'
            '  QJsonObject output{\n'
            '    {QStringLiteral("systolic"), 120},\n'
            '    {QStringLiteral("diastolic"), 80},\n'
            '  };\n'
            '  appData.append(QStringLiteral("measurement.blood_pressure"), output);\n'
            '}\n')
        cpp_ok = run("schema", "check", str(project), "--strict")
        if cpp_ok.returncode != 0:
            print(cpp_ok.stdout + cpp_ok.stderr, file=sys.stderr)
            print("schema check failed on a C++ QJsonObject payload", file=sys.stderr)
            return 1

        source.write_text(
            'extern "C" void demo() {\n'
            '  QJsonObject output;\n'
            '  output.insert(QStringLiteral("systolic"), 120);\n'
            '  output.insert(QStringLiteral("diastolic"), 80);\n'
            '  appData.append(QStringLiteral("measurement.blood_pressure"), output);\n'
            '}\n')
        cpp_insert = run("schema", "check", str(project), "--strict")
        if cpp_insert.returncode != 0:
            print(cpp_insert.stdout + cpp_insert.stderr, file=sys.stderr)
            print("schema check failed on C++ QJsonObject::insert", file=sys.stderr)
            return 1

        source.write_text(
            'extern "C" void demo() {\n'
            '  QJsonObject output{\n'
            '    {QStringLiteral("systolic"), 120},\n'
            '    {QStringLiteral("diastolic"), 80},\n'
            '    {QStringLiteral("pulse"), 70},\n'
            '  };\n'
            '  appData.append(QStringLiteral("measurement.blood_pressure"), output);\n'
            '}\n')
        cpp_bad = run("schema", "check", str(project))
        if cpp_bad.returncode == 0 or "pulse" not in cpp_bad.stderr:
            print(cpp_bad.stdout + cpp_bad.stderr, file=sys.stderr)
            print("schema check missed a C++ payload field", file=sys.stderr)
            return 1

        # 动态键无法静态确定：默认只警告，--strict 必须失败。
        source.write_text(
            'extern "C" void demo() {\n'
            '  const payload = { "systolic": 120, "diastolic": 80, [key]: 1 };\n'
            '  appData.append("measurement.blood_pressure", payload);\n'
            '}\n')
        warned = run("schema", "check", str(project))
        if warned.returncode != 0 or "[WARN]" not in warned.stderr:
            print(warned.stdout + warned.stderr, file=sys.stderr)
            print("schema check did not warn about a dynamic key", file=sys.stderr)
            return 1
        strict = run("schema", "check", str(project), "--strict")
        if strict.returncode == 0:
            print("schema check --strict accepted a dynamic key", file=sys.stderr)
            return 1

    print("[ok] schema_tool_test: init/check/migrate/force/dynamic")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

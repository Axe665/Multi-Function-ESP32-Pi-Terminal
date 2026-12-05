#!/usr/bin/env python3
"""Keep the standalone SDK devkit copy in sync with the root module-devkit.

The root module-devkit is the canonical developer-facing copy. The SDK snapshot
under sdk/esp-firmware/module-devkit must expose the same schema tooling and the
same v3 example manifest, otherwise an SDK user gets a package the terminal
rejects.

This is intentionally an allowlist, not a directory mirror: the SDK snapshot also
contains firmware history and docs that do not exist in the root copy.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "module-devkit"
TARGET = ROOT / "sdk" / "esp-firmware" / "module-devkit"
MANIFEST = TARGET / "SYNC-MANIFEST.json"

ALLOWLIST = (
    "module_devkit.py",
    "README.md",
    "docs/AI-CODING-GUIDE.md",
    "sdk/include/pi_module_api.h",
    # C++ 封装层：v2/v3 的 network_request / file_request / data_directory 只有这里
    # 有安全封装。不同步的话 SDK 用户拿到的是 36 行的旧版，得自己判空函数指针。
    "sdk/include/pi_module_sdk.h",
    # 模板工程：SDK 用户 expand 出来的就是这些文件。它们必须与主 devkit 逐字一致，
    # 否则独立 SDK 会给出不带 Qt 6.5.3 门槛、没有交叉工具链的旧模板——正是
    # 「照着老版本开发」的源头。
    "template/CMakeLists.txt",
    "template/module.cpp",
    "template/module_manifest.h.in",
    "template/qml/ModulePage.qml",
    "template/tests/module_test.cpp",
    "toolchain/module-aarch64.cmake",
    "template/manifest.json",
    # 模板固件工程：以前只同步了主机侧模板，固件侧停在旧版——缺 main/idf_component.yml
    # 会让 module_data_service 因为找不到 mdns 组件直接编译失败，缺运行期 TLS 身份
    # 说明则会让 LAN 会话卡在 pin_sha256 上。固件侧必须跟着一起同步。
    "template/firmware/CMakeLists.txt",
    "template/firmware/partitions.csv",
    "template/firmware/sdkconfig.defaults",
    "template/firmware/main/CMakeLists.txt",
    "template/firmware/main/main.c",
    "template/firmware/main/Kconfig.projbuild",
    "template/firmware/main/idf_component.yml",
    "tools/package_tool.py",
    "examples/smart-planter/manifest.json",
    # 示例页面的注入清单注释也必须同步：它是 SDK 用户照抄的样板，写着
    # 「可用注入项只有三个」会把 appAdvice / appNetwork / appFiles 全漏掉。
    "examples/smart-planter/qml/ModulePage.qml",
)


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def pairs():
    return [(SOURCE / name, TARGET / name, name) for name in ALLOWLIST]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--check", action="store_true", help="read-only sync check")
    modes.add_argument("--write", action="store_true", help="copy allowlisted files")
    args = parser.parse_args()

    expected = {}
    problems = []
    for source, target, name in pairs():
        if not source.is_file() or source.is_symlink():
            problems.append(f"missing or symlinked source: {name}")
            continue
        expected[name] = {"sha256": digest(source)}
        if not target.is_file() or target.is_symlink():
            problems.append(f"missing or symlinked SDK copy: {name}")
            continue
        if digest(target) != expected[name]["sha256"]:
            problems.append(f"SDK copy differs: {name}")

    if args.check:
        current = {}
        if MANIFEST.is_file():
            try:
                current = json.loads(MANIFEST.read_text()).get("files", {})
            except (OSError, json.JSONDecodeError):
                problems.append("invalid SYNC-MANIFEST.json")
        if current != expected:
            problems.append("SYNC-MANIFEST.json is stale; run --write")
        if problems:
            for problem in problems:
                print(f"[FAIL] {problem}")
            return 1
        print(f"SDK devkit sync verified: {len(expected)} files")
        return 0

    if problems:
        # --write may legitimately replace a differing copy, but never a missing
        # source or a symlink.
        fatal = [p for p in problems if p.startswith("missing or symlinked source")]
        if fatal:
            for problem in fatal:
                print(f"[FAIL] {problem}")
            return 1
    for source, target, name in pairs():
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(source.read_bytes())
        print(f"synced {name}")
    MANIFEST.write_text(
        json.dumps({"format": 1, "files": expected}, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    print(f"SDK devkit sync written: {len(expected)} files")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

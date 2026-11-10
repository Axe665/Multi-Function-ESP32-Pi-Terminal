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
    "template/manifest.json",
    "tools/package_tool.py",
    "examples/smart-planter/manifest.json",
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

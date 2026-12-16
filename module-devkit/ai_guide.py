#!/usr/bin/env python3
"""Generate a project-specific AI coding handoff without copying secrets."""
import argparse
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent
GUIDE = ROOT / "docs" / "AI-CODING-GUIDE.md"

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("project")
parser.add_argument("--transport", choices=("LAN", "BLE", "DUAL_BLE_FIRST", "DUAL_LAN_FIRST"), required=True)
parser.add_argument("--module-id", type=int, required=True)
parser.add_argument("--output", default="AI-CONTEXT.md")
args = parser.parse_args()
if not 1 <= args.module_id <= 255:
    raise SystemExit("module-id must be 1..255")
project = Path(args.project).resolve()
if not (project / "manifest.json").is_file():
    raise SystemExit(f"not a module project: {project}")
manifest = json.loads((project / "manifest.json").read_text(encoding="utf-8"))
text = f'''# AI Context: {manifest.get("name", "module")}\n\n'''
text += f'''This is a module-devkit project. Work only inside: `{project}`\n\n'''
text += f'''- module_id: `{args.module_id}`\n- transport: `{args.transport}`\n- SDK guide: `{GUIDE}`\n- physical checklist: `{ROOT / "docs" / "PHYSICAL-PI-TEST.md"}`\n\n'''
text += '''Never read or print private keys, tokens, Wi-Fi passwords, or private sdkconfig files.\n\n'''
text += '''首先运行 `module_devkit.py quickstart <project> --non-interactive --transport <LAN|BLE|DUAL_BLE_FIRST|DUAL_LAN_FIRST>`，按提示完成 init→validate/schema→test→build→package-sign→verify→mock→firmware。开发密钥、开发 token 与开发 sdkconfig 只在本机 `.devkit/`，不入库；开发包不能直接装生产 Pi。\n\n'''
text += '''本地 mock 只覆盖 LAN/TLS + session_open/package_get/data 闭环；BLE/双模的本地 mock 只到构建、签名与协议帧层，真实 BlueZ/GATT/SMP 配对与挑战应答必须真机验收。先向开发者确认硬件引脚、命令、payload schema 与验收条件，再按 AI-CODING-GUIDE.md 分阶段推进；未实际执行的物理验收不能声称通过。\n'''
(project / args.output).write_text(text, encoding="utf-8")
print(project / args.output)

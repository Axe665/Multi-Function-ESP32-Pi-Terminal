"""Command line interface for the acceptance toolchain."""
from __future__ import annotations

import argparse
import shutil
import sys
from datetime import datetime
from pathlib import Path
from typing import Any

from . import __version__
from .config import ConfigError, load_config
from .models import EXIT_CODES, OverallStatus, Status
from .reporting import OVERALL_LABELS, render_plan, write_run_outputs
from .runner import AcceptanceRun, restore_existing_run
from .workflow import SUITE_ORDER, SUITE_TITLES

VALID_TARGET_SUITES = [s for s in SUITE_ORDER if s != "preflight"]


class ToolError(RuntimeError):
    pass


class Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:  # noqa: D401
        self.print_usage(sys.stderr)
        self.exit(64, f"{self.prog}: 错误：{message}\n")


def _add_config(p: argparse.ArgumentParser) -> None:
    p.add_argument("--config", metavar="FILE", default=None, help="验收 TOML 配置；默认在 cwd 或工具链根目录找 acceptance.toml")
    p.add_argument("--env-file", metavar="FILE", default=None, help="可选：KEY=VALUE 环境文件（云端口令/TOTP 等秘密）")


def _add_suite(p: argparse.ArgumentParser, help_text: str) -> None:
    p.add_argument("--suite", action="append", metavar="SUITE", help=help_text)


def _default_config_path() -> Path:
    candidates = [
        Path.cwd() / "acceptance.toml",
        Path(__file__).resolve().parents[2] / "acceptance.toml",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return candidates[0]


def _load(args: argparse.Namespace):
    config_path = Path(args.config).expanduser() if getattr(args, "config", None) else _default_config_path()
    return load_config(config_path, env_file=getattr(args, "env_file", None))


def _flatten_suite_tokens(values: list[str] | None) -> list[str]:
    tokens: list[str] = []
    for value in values or []:
        for token in str(value).split(","):
            token = token.strip()
            if token:
                tokens.append(token)
    return tokens


def _resolve_targets(cfg: Any, values: list[str] | None, *, mode: str) -> list[str]:
    provided = bool(_flatten_suite_tokens(values))
    tokens = _flatten_suite_tokens(values) or list(cfg.default_suites or [])
    if not tokens and not provided:
        tokens = list(VALID_TARGET_SUITES)
    if any(t == "all" for t in tokens):
        tokens = list(VALID_TARGET_SUITES)
    tokens = [t for t in tokens if t != "preflight"]
    unknown = sorted({t for t in tokens if t not in VALID_TARGET_SUITES})
    if unknown:
        raise ToolError("未知套件：" + "、".join(unknown) + "；可用：" + "、".join(VALID_TARGET_SUITES) + "、all")
    if mode == "preflight":
        if not tokens:
            tokens = list(VALID_TARGET_SUITES)
    elif not tokens:
        if provided:
            raise ToolError("apply/plan 至少需要一个非预检套件；只做预检请使用 preflight 命令")
        tokens = list(VALID_TARGET_SUITES)
    ordered = [s for s in VALID_TARGET_SUITES if s in set(tokens)]
    if not ordered:
        raise ToolError("未解析出有效套件")
    return ordered


def _interactive_mode(args: argparse.Namespace) -> bool:
    if getattr(args, "interactive", False):
        return True
    if getattr(args, "non_interactive", False):
        return False
    return sys.stdin.isatty()


def _print_summary(state: Any, run_dir: Path) -> None:
    print("", flush=True)
    print(f"总体状态：{state.overall}（{OVERALL_LABELS.get(state.overall, state.overall)}）", flush=True)
    print(f"运行目录：{run_dir}", flush=True)
    print(f"报告：{run_dir / 'REPORT.md'}", flush=True)
    print(f"摘要：{run_dir / 'summary.json'}", flush=True)


def cmd_plan(args: argparse.Namespace) -> int:
    cfg = _load(args)
    targets = _resolve_targets(cfg, args.suite, mode="plan")
    print(render_plan(cfg, targets))
    return 0


def cmd_preflight(args: argparse.Namespace) -> int:
    cfg = _load(args)
    targets = _resolve_targets(cfg, args.suite, mode="preflight")
    run = AcceptanceRun(cfg, mode="preflight", target_suites=targets, interactive=False, yes=True)
    state, run_dir = run.run()
    _print_summary(state, run_dir)
    return EXIT_CODES[OverallStatus(state.overall)]


def cmd_apply(args: argparse.Namespace) -> int:
    cfg = _load(args)
    targets = _resolve_targets(cfg, args.suite, mode="apply")
    interactive = _interactive_mode(args)
    if not interactive and not args.yes:
        raise ToolError("非交互 apply 需要 --yes（或使用 preflight 只读预检）")
    run = AcceptanceRun(cfg, mode="apply", target_suites=targets, interactive=interactive, yes=args.yes)
    state, run_dir = run.run()
    _print_summary(state, run_dir)
    return EXIT_CODES[OverallStatus(state.overall)]


def _allowed_known_gaps(state: Any) -> set[str]:
    node = (state.config_snapshot or {}).get("known_gaps") or {}
    values = node.get("allow") or []
    return set(str(v) for v in values)


def _find_run_dir(raw: str) -> Path:
    path = Path(raw).expanduser()
    if path.is_file() and path.name == "run.json":
        return path.parent.resolve()
    return path.resolve()


def cmd_checkpoint(args: argparse.Namespace) -> int:
    from .models import RunState

    run_dir = _find_run_dir(args.run)
    state_path = run_dir / "run.json"
    if not state_path.is_file():
        raise ToolError(f"找不到运行记录：{state_path}")
    state = RunState.load(state_path)
    if state.aborted_reason:
        raise ToolError(f"该运行已中止，不能用 checkpoint 视为完成：{state.aborted_reason}")
    result = next((r for r in state.results if r.id == args.check), None)
    if result is None:
        raise ToolError(f"运行记录中没有检查 {args.check}")
    if result.kind != "manual":
        raise ToolError(f"检查 {args.check} 不是人工检查")
    status_map = {
        "pass": Status.PASS,
        "fail": Status.FAIL,
        "known-gap": Status.KNOWN_GAP,
        "known_gap": Status.KNOWN_GAP,
        "skip": Status.SKIP,
        "pending": Status.MANUAL_PENDING,
    }
    status = status_map.get(args.status)
    if status is None:
        raise ToolError("--status 只能是 pass/fail/known-gap/skip/pending")
    if status == Status.KNOWN_GAP:
        if not result.known_gap_id:
            raise ToolError("该检查没有配置 known_gap_id，不能标为 known-gap")
        if result.known_gap_id not in _allowed_known_gaps(state):
            raise ToolError(f"known-gap {result.known_gap_id} 未在本次运行允许列表中")
    manual_dir = run_dir / "evidence" / "manual" / result.id
    manual_dir.mkdir(parents=True, exist_ok=True)
    for raw in args.evidence or []:
        source = Path(raw).expanduser()
        if not source.is_file():
            raise ToolError(f"证据文件不存在或不是普通文件：{source}")
        target = manual_dir / source.name
        index = 2
        while target.exists():
            target = manual_dir / f"{source.stem}-{index}{source.suffix}"
            index += 1
        shutil.copy2(source, target)
    files = sorted(p for p in manual_dir.rglob("*") if p.is_file())
    result.evidence = [str(p.relative_to(run_dir)) for p in files]
    result.finished_at = datetime.now().astimezone().isoformat(timespec="seconds")
    if args.note is not None:
        result.manual_note = args.note
    labels = {
        Status.PASS: "通过",
        Status.FAIL: "失败",
        Status.KNOWN_GAP: "known-gap",
        Status.SKIP: "跳过",
        Status.MANUAL_PENDING: "待人工确认",
    }
    result.status = status.value
    result.message = "checkpoint：" + labels[status] + (f"（证据文件 {len(files)} 个）" if files else "（证据目录无文件）")
    if isinstance(result.observed, dict):
        observed = dict(result.observed)
    else:
        observed = {} if result.observed is None else {"previous": result.observed}
    observed["checkpoint"] = True
    observed["checkpoint_status"] = status.value
    result.observed = observed
    state.finished_at = datetime.now().astimezone().isoformat(timespec="seconds")
    state.evaluate()
    state.save(state_path)
    write_run_outputs(state, run_dir)
    print(f"已更新 {result.id} → {result.status}", flush=True)
    _print_summary(state, run_dir)
    return 0


def cmd_restore(args: argparse.Namespace) -> int:
    run_dir = _find_run_dir(args.run)
    if not (run_dir / "run.json").is_file():
        raise ToolError(f"找不到运行记录：{run_dir / 'run.json'}")
    cfg = None
    if args.config:
        cfg = load_config(Path(args.config).expanduser(), env_file=None)
    state, errors = restore_existing_run(run_dir, cfg)
    for message in errors:
        print(f"恢复失败：{message}", file=sys.stderr, flush=True)
    print(f"恢复后状态：{state.overall}", flush=True)
    print(f"运行目录：{run_dir}", flush=True)
    print(f"报告：{run_dir / 'REPORT.md'}", flush=True)
    return 1 if errors else 0


def cmd_report(args: argparse.Namespace) -> int:
    from .models import RunState

    run_dir = _find_run_dir(args.run)
    state_path = run_dir / "run.json"
    if not state_path.is_file():
        raise ToolError(f"找不到运行记录：{state_path}")
    state = RunState.load(state_path)
    write_run_outputs(state, run_dir)
    print(f"报告：{run_dir / 'REPORT.md'}", flush=True)
    print(f"摘要：{run_dir / 'summary.json'}", flush=True)
    return 0


def cmd_version(_args: argparse.Namespace) -> int:
    print(__version__)
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = Parser(prog="orpi-acceptance", description="端–边–云验收工具链")
    parser.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    sub = parser.add_subparsers(dest="command", metavar="COMMAND")
    sub.required = True

    plan = sub.add_parser("plan", help="输出离线验收计划（不访问设备/云）")
    _add_config(plan)
    _add_suite(plan, "目标套件；可重复/逗号分隔；all 表示全部非预检套件")
    plan.set_defaults(func=cmd_plan)

    preflight = sub.add_parser("preflight", help="只读预检；不注入样本、不改时钟、不生成云端 AI 报告")
    _add_config(preflight)
    _add_suite(preflight, "预检范围对应的目标套件；缺省为全部")
    preflight.set_defaults(func=cmd_preflight)

    apply = sub.add_parser("apply", help="执行验收；自动先预检，变更需显式确认")
    _add_config(apply)
    _add_suite(apply, "目标套件；缺省为配置默认或全部；all 表示全部")
    apply.add_argument("--yes", action="store_true", help="跳过 apply 的总体确认；人工检查点仍会等待交互输入")
    group = apply.add_mutually_exclusive_group()
    group.add_argument("--interactive", action="store_true", help="强制交互（人工检查点等待操作员）")
    group.add_argument("--non-interactive", action="store_true", help="不等待人工输入，人工检查点保留为待确认")
    apply.set_defaults(func=cmd_apply)

    checkpoint = sub.add_parser("checkpoint", help="做事后补记人工检查点状态")
    checkpoint.add_argument("--run", required=True, metavar="RUN_DIR", help="运行目录（或其中的 run.json）")
    checkpoint.add_argument("--check", required=True, metavar="CHECK_ID", help="人工检查 ID")
    checkpoint.add_argument("--status", required=True, choices=["pass", "fail", "known-gap", "known_gap", "skip", "pending"], help="目标状态")
    checkpoint.add_argument("--note", default=None, help="人工备注")
    checkpoint.add_argument("--evidence", nargs="*", metavar="FILE", help="可选：复制到人工证据目录的文件")
    checkpoint.set_defaults(func=cmd_checkpoint)

    restore = sub.add_parser("restore", help="对中断/异常运行恢复 Pi 时钟与配置备份")
    restore.add_argument("--run", required=True, metavar="RUN_DIR", help="运行目录（或其中的 run.json）")
    restore.add_argument("--config", metavar="FILE", default=None, help="可选：配置路径；缺省取运行记录中的 config_path")
    restore.set_defaults(func=cmd_restore)

    report = sub.add_parser("report", help="用 run.json 重新生成 REPORT.md 与 summary.json")
    report.add_argument("--run", required=True, metavar="RUN_DIR", help="运行目录（或其中的 run.json）")
    report.set_defaults(func=cmd_report)

    version = sub.add_parser("version", help="输出版本")
    version.set_defaults(func=cmd_version)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (ConfigError, ToolError) as exc:
        print(f"错误：{exc}", file=sys.stderr, flush=True)
        return 64
    except KeyboardInterrupt:
        print("已中断。", file=sys.stderr, flush=True)
        return 130
    except Exception as exc:  # noqa: BLE001
        print(f"工具执行失败：{type(exc).__name__}: {exc}", file=sys.stderr, flush=True)
        import traceback

        traceback.print_exc(file=sys.stderr)
        return 70


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())

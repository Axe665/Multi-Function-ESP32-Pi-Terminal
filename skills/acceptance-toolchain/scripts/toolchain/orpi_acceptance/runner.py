"""Orchestration for plan/preflight/apply/checkpoint/restore."""
from __future__ import annotations

import hashlib
import json
import re
import sys
import time
import traceback
from datetime import datetime
from pathlib import Path
from typing import Any

from . import __version__
from .checks import HANDLERS
from .clients import CloudClient, EdgeClient, PiClient, RemoteError
from .config import Config
from .models import (
    CheckResult,
    CheckSpec,
    EXIT_CODES,
    OverallStatus,
    Outcome,
    RunState,
    Status,
    overall_status,
)
from .workflow import CHECKS, KNOWN_GAPS, SUITE_ORDER, SUITE_TITLES


def now_iso() -> str:
    return datetime.now().astimezone().isoformat(timespec="seconds")


def _window_contains(minute: int, start: int, end: int) -> bool:
    if start < end:
        return start <= minute < end
    return minute >= start or minute < end


def select_specs(target_suites: list[str], *, only_preflight: bool = False) -> list[CheckSpec]:
    target_set = set(target_suites)
    selected: list[CheckSpec] = []
    for spec in CHECKS:
        if spec.suite == "preflight":
            if not spec.when_suites or target_set.intersection(spec.when_suites):
                selected.append(spec)
        elif not only_preflight and spec.suite in target_set:
            selected.append(spec)
    return selected


def new_run_dir(run_root: Path, prefix: str) -> Path:
    run_root.mkdir(parents=True, exist_ok=True)
    base = run_root / f"{prefix}-{datetime.now().strftime('%Y%m%d-%H%M%S')}"
    candidate = base
    counter = 2
    while candidate.exists():
        candidate = Path(str(base) + f"-{counter}")
        counter += 1
    candidate.mkdir(parents=True)
    return candidate


class Context:
    def __init__(
        self,
        cfg: Config,
        state: RunState,
        run_dir: Path,
        *,
        apply: bool,
        interactive: bool,
        scope_suites: list[str],
    ):
        self.cfg = cfg
        self.state = state
        self.run_dir = run_dir
        self.apply = apply
        self.interactive = interactive
        self.selected_suites = list(scope_suites)
        self.allowed_known_gaps = cfg.allowed_known_gaps
        self.suite_log_baseline: dict[str, dict[str, Any]] = {}
        self.pi = PiClient(cfg)
        self.edge = EdgeClient(cfg)
        self.cloud = CloudClient(cfg)

    @property
    def evidence_dir(self) -> Path:
        return self.run_dir / "evidence"

    def persist(self) -> None:
        self.state.save(self.run_dir / "run.json")

    def _evidence_path(self, relative: str) -> Path:
        rel = Path(relative)
        if rel.is_absolute() or ".." in rel.parts:
            raise ValueError(f"非法证据路径：{relative}")
        target = self.run_dir / "evidence" / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        return target

    def save_json(self, relative: str, data: Any) -> str:
        target = self._evidence_path(relative)
        target.write_text(json.dumps(data, ensure_ascii=False, indent=2, default=str) + "\n", encoding="utf-8")
        return str((self.run_dir / "evidence" / relative).relative_to(self.run_dir))

    def save_text(self, relative: str, text: str) -> str:
        target = self._evidence_path(relative)
        target.write_text(text, encoding="utf-8")
        return str((self.run_dir / "evidence" / relative).relative_to(self.run_dir))

    # ------------------------------------------------------------ clock
    def clock_in_window(self) -> bool:
        now = self.pi.local_time_of_day_minutes()
        return _window_contains(
            now,
            int(self.cfg.get("night.start_min", 1380)),
            int(self.cfg.get("night.end_min", 420)),
        )

    def ensure_night_clock(self) -> dict[str, Any]:
        if self.state.clock.get("changed") and not self.state.clock.get("restored"):
            return self.state.clock
        start = int(self.cfg.get("night.start_min", 1380))
        end = int(self.cfg.get("night.end_min", 420))
        simulate = bool(self.cfg.get("night.simulate_clock", True))
        now_minute = self.pi.local_time_of_day_minutes()
        if _window_contains(now_minute, start, end):
            info = {
                "in_window": True,
                "changed": False,
                "restored": False,
                "start_min": start,
                "end_min": end,
                "local_minute_of_day": now_minute,
                "original_local": self.pi.local_datetime(),
            }
            self.state.clock = info
            self.persist()
            return info
        if not simulate:
            raise RemoteError("Pi 当前不在夜间时段，且 night.simulate_clock=false")
        if not self.pi.sudo_available():
            raise RemoteError("Pi 缺少 passwordless sudo，无法模拟夜间时钟")
        original_epoch = self.pi.now_epoch()
        original_local = self.pi.local_datetime()
        target_epoch = self.pi.target_epoch_today_or_tomorrow(str(self.cfg.get("night.simulate_at", "02:00")))
        info = {
            "in_window": False,
            "changed": True,
            "restored": False,
            "start_min": start,
            "end_min": end,
            "local_minute_of_day": now_minute,
            "original_epoch": original_epoch,
            "original_local": original_local,
            "target_epoch": target_epoch,
            "changed_at": now_iso(),
        }
        # Persist before touching the clock so an interrupted run can be restored
        # with the ``restore`` command.
        self.state.clock = info
        self.state.add_side_effect("pi_clock_simulation", {"original_epoch": original_epoch, "target_epoch": target_epoch})
        self.persist()
        self.pi.set_epoch(target_epoch)
        actual_epoch = self.pi.now_epoch()
        actual_minute = self.pi.local_time_of_day_minutes()
        if not _window_contains(actual_minute, start, end):
            raise RemoteError("设置 Pi 时钟后仍不在夜间时段")
        info["actual_epoch"] = actual_epoch
        info["in_window"] = True
        self.state.clock = info
        self.persist()
        return info

    def restore_clock(self) -> list[str]:
        errors: list[str] = []
        info = self.state.clock or {}
        if not info.get("changed") or info.get("restored"):
            return errors
        original = info.get("original_epoch")
        if original is None:
            errors.append("缺少 Pi 时钟原始时间，无法自动恢复")
        else:
            try:
                self.pi.set_epoch(int(original))
                info["restored"] = True
                info["restored_at"] = now_iso()
                info["restored_epoch"] = self.pi.now_epoch()
                self.state.clock = info
                self.persist()
            except Exception as exc:  # noqa: BLE001
                errors.append(f"Pi 时钟恢复失败：{exc}")
                info["restore_error"] = str(exc)
                self.state.clock = info
                self.persist()
        return errors

    # ------------------------------------------------------------ backups
    def backup_pi_files(self) -> None:
        backup_paths = [str(x) for x in (self.cfg.get("pi.backup_files", []) or [])]
        restore_paths = self.cfg.get("pi.restore_files")
        if restore_paths is None:
            restore_set = set(backup_paths)
        else:
            restore_set = {str(x) for x in (restore_paths or [])}
        backup_dir = self.run_dir / "backups"
        backup_dir.mkdir(parents=True, exist_ok=True)
        records: list[dict[str, Any]] = []
        for index, remote_path in enumerate(backup_paths):
            basename = re.sub(r"[^A-Za-z0-9._-]", "_", Path(remote_path).name)[:120] or "config"
            local_name = f"{index:02d}-{hashlib.sha1(remote_path.encode()).hexdigest()[:8]}-{basename}"
            record: dict[str, Any] = {
                "remote_path": remote_path,
                "local_copy": None,
                "existed": False,
                "should_restore": remote_path in restore_set,
                "restored": False,
                "sha256": None,
                "size": None,
            }
            data = self.pi.read_remote_file(remote_path)
            if data is not None:
                local_path = backup_dir / local_name
                local_path.write_bytes(data)
                record.update(
                    {
                        "local_copy": str(local_path.relative_to(self.run_dir)),
                        "existed": True,
                        "sha256": hashlib.sha256(data).hexdigest(),
                        "size": len(data),
                    }
                )
            records.append(record)
        self.state.backups = records
        missing = [r["remote_path"] for r in records if not r["existed"]]
        if missing:
            self.state.notes.append("备份时不存在以下配置路径（未恢复）：" + "、".join(missing))
        self.persist()

    def restore_files(self) -> list[str]:
        errors: list[str] = []
        changed = False
        for record in self.state.backups:
            if not record.get("should_restore") or not record.get("existed") or record.get("restored"):
                continue
            local_copy = record.get("local_copy")
            if not local_copy:
                errors.append(f"缺少备份文件：{record.get('remote_path')}")
                continue
            local_path = self.run_dir / local_copy
            try:
                data = local_path.read_bytes()
                self.pi.write_remote_file(str(record["remote_path"]), data)
                record["restored"] = True
                record["restored_at"] = now_iso()
                changed = True
            except Exception as exc:  # noqa: BLE001
                errors.append(f"恢复 {record.get('remote_path')} 失败：{exc}")
                record["restore_error"] = str(exc)
        if changed:
            self.persist()
        return errors


def _synthetic_result(
    *,
    result_id: str,
    suite: str,
    title: str,
    status: Status,
    message: str,
    required: bool = True,
) -> CheckResult:
    return CheckResult(
        id=result_id,
        suite=suite,
        title=title,
        kind="auto",
        status=status.value,
        required=required,
        mutates=False,
        known_gap_id=None,
        message=message,
        started_at=now_iso(),
        finished_at=now_iso(),
        duration_s=0.0,
    )


class AcceptanceRun:
    def __init__(
        self,
        cfg: Config,
        *,
        mode: str,
        target_suites: list[str],
        interactive: bool,
        yes: bool,
    ):
        self.cfg = cfg
        self.mode = mode
        self.apply = mode == "apply"
        self.target_suites = [s for s in SUITE_ORDER if s in set(target_suites) and s != "preflight"]
        self.interactive = interactive
        self.yes = yes
        self.scope_suites = ["preflight", *self.target_suites]
        prefix = "apply" if self.apply else "preflight"
        self.run_dir = new_run_dir(cfg.run_root, prefix)
        state_suites = ["preflight", *self.target_suites] if self.apply else ["preflight"]
        self.state = RunState(
            run_id=self.run_dir.name,
            started_at=now_iso(),
            finished_at=None,
            apply=self.apply,
            suites=state_suites,
            config_snapshot=cfg.sanitized(),
            config_path=str(cfg.path),
            tool_version=__version__,
        )
        if not self.apply:
            self.state.notes.append("预检范围：" + "、".join(self.target_suites))
        self.state.overall = OverallStatus.INCOMPLETE.value
        self.context = Context(
            cfg,
            self.state,
            self.run_dir,
            apply=self.apply,
            interactive=interactive,
            scope_suites=self.scope_suites,
        )

    # ---------------------------------------------------------- helpers
    def _normalize_outcome(self, spec: CheckSpec, outcome: Outcome) -> Outcome:
        if outcome.status == Status.KNOWN_GAP:
            if not spec.known_gap_id:
                return Outcome(Status.FAIL, "known-gap 结果没有对应的 known_gap_id：" + outcome.message)
            if spec.known_gap_id not in self.context.allowed_known_gaps:
                return Outcome(
                    Status.FAIL,
                    outcome.message + f"（known-gap {spec.known_gap_id} 未在 [known_gaps].allow 中启用）",
                    observed=outcome.observed,
                    evidence=outcome.evidence,
                )
        return outcome

    def _record_result(self, spec: CheckSpec, outcome: Outcome, started: str, started_mono: float) -> CheckResult:
        outcome = self._normalize_outcome(spec, outcome)
        result = CheckResult(
            id=spec.id,
            suite=spec.suite,
            title=spec.title,
            kind=spec.kind,
            status=outcome.status.value,
            required=spec.required,
            mutates=spec.mutates,
            known_gap_id=spec.known_gap_id,
            message=outcome.message,
            observed=outcome.observed,
            evidence=outcome.evidence,
            started_at=started,
            finished_at=now_iso(),
            duration_s=round(time.monotonic() - started_mono, 3),
            manual_note=outcome.manual_note,
        )
        return result

    def _print_result(self, result: CheckResult) -> None:
        glyph = {
            Status.PASS.value: "[PASS]",
            Status.FAIL.value: "[FAIL]",
            Status.KNOWN_GAP.value: "[KNOWN-GAP]",
            Status.MANUAL_PENDING.value: "[PENDING]",
            Status.SKIP.value: "[SKIP]",
            Status.INFO.value: "[INFO]",
        }.get(result.status, "[?]")
        print(f"{glyph} {result.id} {result.title} — {result.message}", flush=True)

    # ---------------------------------------------------------- manual
    def _prompt_manual(self, spec: CheckSpec) -> Outcome:
        evidence_dir = self.run_dir / "evidence" / "manual" / spec.id
        evidence_dir.mkdir(parents=True, exist_ok=True)
        print("", flush=True)
        print(f"===== 人工检查：{spec.title} ({spec.id}) =====", flush=True)
        if spec.manual_instructions:
            print(spec.manual_instructions, flush=True)
        print(f"证据目录：{evidence_dir}", flush=True)
        if not self.interactive:
            print("当前为非交互模式，保留 MANUAL_PENDING；可用 checkpoint 命令补记。", flush=True)
            return Outcome(
                Status.MANUAL_PENDING,
                "待人工确认（非交互模式）；可用 checkpoint 补记",
                observed={"manual": True},
                evidence=[],
            )
        known_ok = bool(spec.known_gap_id and spec.known_gap_id in self.context.allowed_known_gaps)
        while True:
            options = "1=通过 2=失败 4=跳过 Enter=稍后补记"
            if known_ok:
                options = "1=通过 2=失败 3=known-gap 4=跳过 Enter=稍后补记"
            try:
                choice = input(f"选择 [{options}]: ").strip()
            except EOFError:
                choice = ""
            if choice in ("", "1", "2", "4") or (choice == "3" and known_ok):
                break
            print("无效选择，请重新输入。", flush=True)
        if choice == "":
            return Outcome(
                Status.MANUAL_PENDING,
                "延迟确认；可用 checkpoint 命令补记",
                observed={"manual": True},
                evidence=[],
            )
        try:
            note = input("备注（可留空）：").strip()
        except EOFError:
            note = ""
        status = {
            "1": Status.PASS,
            "2": Status.FAIL,
            "3": Status.KNOWN_GAP,
            "4": Status.SKIP,
        }[choice]
        files = sorted(p for p in evidence_dir.rglob("*") if p.is_file())
        evidence = [str(p.relative_to(self.run_dir)) for p in files]
        messages = {
            Status.PASS: "操作员确认通过",
            Status.FAIL: "操作员确认失败",
            Status.KNOWN_GAP: "操作员确认为已知条件",
            Status.SKIP: "操作员选择跳过",
        }
        return Outcome(
            status,
            messages[status] + (f"；证据文件 {len(files)} 个" if files else "；证据目录未发现文件"),
            observed={"manual": True, "evidence_files": len(files)},
            evidence=evidence,
            manual_note=note or None,
        )

    # ---------------------------------------------------------- execution
    def _run_spec(self, spec: CheckSpec) -> None:
        started = now_iso()
        started_mono = time.monotonic()
        if spec.kind == "manual":
            outcome = self._prompt_manual(spec)
        else:
            handler = HANDLERS.get(spec.id)
            if handler is None:
                outcome = Outcome(Status.FAIL, f"未实现自动检查处理器：{spec.id}")
            else:
                try:
                    outcome = handler(self.context, spec)
                except BaseException as exc:  # noqa: BLE001 - KeyboardInterrupt is handled by the caller
                    if isinstance(exc, KeyboardInterrupt):
                        raise
                    outcome = Outcome(
                        Status.FAIL,
                        f"自动检查异常：{type(exc).__name__}: {exc}",
                        evidence=[],
                    )
                    print(f"[ERROR] {spec.id}: {exc}", file=sys.stderr, flush=True)
                    traceback.print_exc(file=sys.stderr)
        result = self._record_result(spec, outcome, started, started_mono)
        self.state.add_result(result)
        self.context.persist()
        self._print_result(result)

    def _run_specs(self, specs: list[CheckSpec]) -> None:
        for spec in specs:
            self._run_spec(spec)

    def _capture_cloud_advice_baseline(self) -> None:
        try:
            gui = self.context.pi.gui_logs()
            self.context.suite_log_baseline["cloud_advice"] = {"gui": gui}
        except Exception as exc:  # noqa: BLE001
            self.context.suite_log_baseline["cloud_advice"] = {"error": str(exc), "gui": ""}
            print(f"[WARN] 无法获取 cloud_advice 日志基线：{exc}", file=sys.stderr, flush=True)

    def _targets_need_pi(self) -> bool:
        return bool(set(self.target_suites) & {"end", "local_advice", "cloud_advice", "edge", "night"})

    def _confirm_apply(self) -> bool:
        if self.yes:
            return True
        if not self.interactive:
            self.state.aborted_reason = "非交互 apply 需要 --yes"
            return False
        target_titles = "、".join(SUITE_TITLES.get(s, s) for s in self.target_suites)
        mutations = [s for s in select_specs(self.target_suites, only_preflight=False) if s.mutates and s.suite != "preflight"]
        manual = [s for s in select_specs(self.target_suites, only_preflight=False) if s.kind == "manual" and s.suite != "preflight"]
        print("", flush=True)
        print("即将执行 apply。", flush=True)
        print(f"目标套件：{target_titles}", flush=True)
        print(f"自动变更项：{len(mutations)}；人工检查点：{len(manual)}", flush=True)
        print("数据副作用（IPC 注入、云 AI 报告、边→云推送、审计等）会保留并记录。", flush=True)
        if self._targets_need_pi():
            print("Pi 配置备份范围：pi.backup_files；自动恢复范围：Pi 时钟与 pi.restore_files。GUI 手动开关按 runbook 恢复。", flush=True)
        else:
            print("本目标套件不依赖 Pi，不备份/恢复 Pi 配置。", flush=True)
        try:
            answer = input("继续？输入 yes 确认，其他任意输入取消：").strip().lower()
        except EOFError:
            answer = ""
        if answer not in ("yes", "y", "是"):
            self.state.aborted_reason = "操作员取消 apply"
            return False
        return True

    def _restore_constraints(self) -> None:
        errors = self.context.restore_clock()
        errors += self.context.restore_files()
        for message in errors:
            print(f"[RESTORE-ERROR] {message}", file=sys.stderr, flush=True)
            self.state.add_result(
                _synthetic_result(
                    result_id="safety.restore",
                    suite="preflight",
                    title="恢复配置/时钟",
                    status=Status.FAIL,
                    message=message,
                )
            )
        if errors:
            self.context.persist()

    def _finalize(self, forced_overall: OverallStatus | None = None) -> None:
        self.state.finished_at = now_iso()
        if forced_overall is not None:
            # An interrupted/aborted run should not be able to hide a restore
            # failure that happened in its finally block.
            if forced_overall == OverallStatus.INCOMPLETE and any(
                result.required and result.status == Status.FAIL.value for result in self.state.results
            ):
                self.state.overall = OverallStatus.FAIL.value
            else:
                self.state.overall = forced_overall.value
        else:
            self.state.evaluate()
        self.state.overall = OverallStatus(self.state.overall).value
        self.context.persist()
        # Reporting is imported lazily to keep plan/preflight imports light.
        from .reporting import write_run_outputs

        write_run_outputs(self.state, self.run_dir)

    def run(self) -> tuple[RunState, Path]:
        self.context.persist()
        preflight_specs = select_specs(self.target_suites, only_preflight=True)
        forced: OverallStatus | None = None
        if self.apply:
            self._run_specs(preflight_specs)
            pre = overall_status(self.state.results)
            if pre in (OverallStatus.FAIL, OverallStatus.INCOMPLETE):
                if self.state.aborted_reason is None:
                    self.state.aborted_reason = "预检未通过，apply 未开始"
                forced = pre
                self._finalize(forced)
                return self.state, self.run_dir
            if not self._confirm_apply():
                self._finalize(OverallStatus.INCOMPLETE)
                return self.state, self.run_dir
            prepared = False
            try:
                if self._targets_need_pi():
                    self.context.backup_pi_files()
                    prepared = True
                target_specs = [s for s in select_specs(self.target_suites, only_preflight=False) if s.suite != "preflight"]
                # Group execution by suite so the cloud_advice baseline is taken
                # immediately before the manual trigger and its checks.
                current_suite = None
                for spec in target_specs:
                    if spec.suite != current_suite:
                        current_suite = spec.suite
                        if current_suite == "cloud_advice":
                            self._capture_cloud_advice_baseline()
                    self._run_spec(spec)
            except KeyboardInterrupt:
                self.state.aborted_reason = "用户中断 apply"
                forced = OverallStatus.INCOMPLETE
            except Exception as exc:  # noqa: BLE001
                self.state.aborted_reason = f"apply 执行异常：{type(exc).__name__}: {exc}"
                force = _synthetic_result(
                    result_id="safety.execute",
                    suite="preflight",
                    title="apply 执行",
                    status=Status.FAIL,
                    message=self.state.aborted_reason,
                )
                self.state.add_result(force)
                forced = OverallStatus.FAIL
                print(f"[ERROR] {exc}", file=sys.stderr, flush=True)
                traceback.print_exc(file=sys.stderr)
            finally:
                if prepared:
                    self._restore_constraints()
            self._finalize(forced)
            return self.state, self.run_dir
        # Preflight-only command
        self._run_specs(preflight_specs)
        self._finalize()
        return self.state, self.run_dir


def restore_existing_run(run_dir: Path, cfg: Config | None = None) -> tuple[RunState, list[str]]:
    """Restore clock/config files for a previous run. Safe to call repeatedly."""
    run_dir = Path(run_dir)
    state = RunState.load(run_dir / "run.json")
    if cfg is None:
        cfg_path = Path(state.config_path)
        from .config import load_config

        cfg = load_config(cfg_path)
    context = Context(
        cfg,
        state,
        run_dir,
        apply=True,
        interactive=False,
        scope_suites=state.suites,
    )
    errors = context.restore_clock()
    errors += context.restore_files()
    for message in errors:
        state.add_result(
            _synthetic_result(
                result_id="safety.restore",
                suite="preflight",
                title="恢复配置/时钟",
                status=Status.FAIL,
                message=message,
            )
        )
    state.finished_at = now_iso()
    state.evaluate()
    if state.aborted_reason and state.overall in (OverallStatus.PASS.value, OverallStatus.PASS_WITH_KNOWN_GAPS.value):
        # A partially executed run must not become a clean pass merely because
        # its already-recorded checks passed.
        state.overall = OverallStatus.INCOMPLETE.value
    context.persist()
    from .reporting import write_run_outputs

    write_run_outputs(state, run_dir)
    return state, errors


# Make lint tools notice that all imported names are intentionally public.
__all__ = [
    "AcceptanceRun",
    "Context",
    "EXIT_CODES",
    "KNOWN_GAPS",
    "OverallStatus",
    "RunState",
    "Status",
    "new_run_dir",
    "restore_existing_run",
    "select_specs",
]

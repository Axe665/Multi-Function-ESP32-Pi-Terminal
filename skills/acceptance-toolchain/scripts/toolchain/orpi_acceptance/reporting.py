"""Markdown plan/report rendering and summary output."""
from __future__ import annotations

import json
from collections import Counter
from pathlib import Path
from typing import Any, Iterable

from .models import OverallStatus, RunState, Status
from .workflow import KNOWN_GAPS, SUITE_ORDER, SUITE_TITLES


STATUS_LABELS = {
    Status.PASS.value: "通过",
    Status.FAIL.value: "失败",
    Status.KNOWN_GAP.value: "known-gap",
    Status.MANUAL_PENDING.value: "待人工确认",
    Status.SKIP.value: "跳过",
    Status.INFO.value: "信息",
}

OVERALL_LABELS = {
    OverallStatus.PASS.value: "通过",
    OverallStatus.PASS_WITH_KNOWN_GAPS.value: "通过（含已知条件）",
    OverallStatus.INCOMPLETE.value: "未完成",
    OverallStatus.FAIL.value: "失败",
}

SUITE_ICON = {
    "preflight": "预检",
    "end": "端",
    "local_advice": "端侧建议",
    "cloud_advice": "云建议",
    "edge": "边",
    "cloud": "云",
    "night": "夜间",
    "demo": "演示机",
}


def _code(value: Any) -> str:
    if isinstance(value, str):
        return "`" + value.replace("`", "\\`") + "`"
    return "`" + json.dumps(value, ensure_ascii=False, default=str) + "`"


def _table_cell(value: Any) -> str:
    text = str(value) if value is not None else ""
    return text.replace("|", "\\|").replace("\n", "<br>").strip()


def _json_block(value: Any) -> str:
    return "```json\n" + json.dumps(value, ensure_ascii=False, indent=2, default=str) + "\n```"


def _evidence_links(evidence: list[str]) -> list[str]:
    return [f"[{item}]({item})" for item in evidence]


def _suite_order(keys: Iterable[str]) -> list[str]:
    known = [s for s in SUITE_ORDER if s in keys]
    return known + sorted(set(keys) - set(known))



def render_plan(cfg: Any, target_suites: list[str]) -> str:
    from .runner import select_specs

    specs = select_specs(target_suites, only_preflight=False)
    by_suite: dict[str, list[Any]] = {}
    for spec in specs:
        by_suite.setdefault(spec.suite, []).append(spec)
    lines: list[str] = []
    lines.append("# 端–边–云验收计划")
    lines.append("")
    lines.append("- 配置文件：" + _code(str(cfg.path)))
    lines.append("- 运行目录：" + _code(str(cfg.run_root)))
    lines.append("- 目标套件：" + "、".join(f"{SUITE_TITLES.get(s, s)}（{s}）" for s in target_suites))
    lines.append("- 本命令不访问端、边、云；`apply` 会自动先跑预检，且需要显式确认。")
    lines.append("- 退出码见 README；已知条件不是通过，会让结果为 `PASS_WITH_KNOWN_GAPS`。")
    lines.append("")
    lines.append("## 检查矩阵")
    for suite in _suite_order(list(by_suite)):
        group = by_suite[suite]
        lines.append("")
        lines.append(f"### {SUITE_TITLES.get(suite, suite)}（{suite}）")
        lines.append("")
        lines.append("| 检查 | 标题 | 类型 | 会变更 | 已知条件 |")
        lines.append("|---|---|---|---|---|")
        for spec in group:
            kind = "人工" if spec.kind == "manual" else "自动"
            mutates = "是" if spec.mutates else ""
            gap = spec.known_gap_id or ""
            if gap and gap in cfg.allowed_known_gaps:
                gap += "（允许）"
            lines.append(
                "| "
                + " | ".join(
                    [
                        f"`{spec.id}`",
                        _table_cell(spec.title),
                        kind,
                        mutates,
                        f"`{gap}`" if gap else "",
                    ]
                )
                + " |"
            )
    allowed_gaps = sorted(cfg.allowed_known_gaps)
    lines.append("")
    lines.append("## 允许的已知条件")
    lines.append("")
    if not allowed_gaps:
        lines.append("当前配置未允许任何 known-gap。")
    else:
        lines.append("这些条目不会算作通过；请确认它们仍是当前部署的真实边界。从 `[known_gaps].allow` 删除即可改为硬失败。")
        lines.append("")
        lines.append("| 条件 ID | 说明 |")
        lines.append("|---|---|")
        for gap_id in allowed_gaps:
            info = KNOWN_GAPS.get(gap_id, {"title": "未定义", "description": "该 ID 不在工具内置条件表中"})
            lines.append(f"| `{gap_id}` | {_table_cell(info.get('title', ''))}：{_table_cell(info.get('description', ''))} |")
    lines.append("")
    lines.append("## 提醒")
    lines.append("")
    lines.append("- 自动变更包括 IPC 样本注入、云端 AI 报告、边→云推送、夜间时钟模拟等；数据副作用不会回滚，会写入运行记录的 `side_effects`。")
    lines.append("- 人工检查点需要操作员看 GUI 并确认；`--non-interactive` 只会将其保留为 `MANUAL_PENDING`，可用 `checkpoint` 补记。")
    lines.append("- 自动配置回滚范围：Pi 时钟以及 `pi.restore_files` 列出的文件；GUI 手动设置按 `WORKFLOW.md` 恢复。")
    lines.append("")
    return "\n".join(lines)


def _counts(results: list[Any]) -> dict[str, int]:
    counter = Counter(r.status for r in results)
    return {status: counter.get(status, 0) for status in STATUS_LABELS}


def write_run_outputs(state: RunState, run_dir: Path) -> None:
    run_dir = Path(run_dir)
    report = render_run_markdown(state)
    (run_dir / "REPORT.md").write_text(report, encoding="utf-8")
    summary = {
        "run_id": state.run_id,
        "overall": state.overall,
        "overall_label": OVERALL_LABELS.get(state.overall, state.overall),
        "mode": "apply" if state.apply else "preflight",
        "apply": state.apply,
        "started_at": state.started_at,
        "finished_at": state.finished_at,
        "suites": state.suites,
        "counts": _counts(state.results),
        "results": [{"id": r.id, "suite": r.suite, "status": r.status, "required": r.required} for r in state.results],
        "side_effect_kinds": sorted({str(x.get("kind")) for x in state.side_effects}),
        "backup_restored": [{"path": b.get("remote_path"), "restored": b.get("restored")} for b in state.backups],
        "clock": state.clock,
        "aborted_reason": state.aborted_reason,
        "notes": state.notes,
        "report": "REPORT.md",
    }
    (run_dir / "summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def render_run_markdown(state: RunState) -> str:
    counts = _counts(state.results)
    lines: list[str] = []
    lines.append("# 端–边–云验收报告")
    lines.append("")
    lines.append(f"- 运行 ID：`{state.run_id}`")
    lines.append(f"- 模式：{'apply' if state.apply else 'preflight（只读）'}")
    lines.append(f"- 总体状态：`{state.overall}`（{OVERALL_LABELS.get(state.overall, state.overall)}）")
    lines.append(f"- 开始：{state.started_at}")
    lines.append(f"- 结束：{state.finished_at or ''}")
    lines.append("- 套件：" + "、".join(f"{SUITE_TITLES.get(s, s)}（{s}）" for s in state.suites))
    lines.append(f"- 配置：`{state.config_path}`")
    lines.append(f"- 工具版本：{state.tool_version}")
    lines.append("")
    if state.aborted_reason:
        lines.append(f"> 中止/异常：{state.aborted_reason}")
        lines.append("")
    lines.append("## 结果摘要")
    lines.append("")
    lines.append("| 状态 | 数量 |")
    lines.append("|---|---|")
    for status, label in STATUS_LABELS.items():
        lines.append(f"| {label} | {counts.get(status, 0)} |")
    lines.append("")
    if state.notes:
        lines.append("## 运行备注")
        lines.append("")
        for note in state.notes:
            lines.append(f"- {note}")
        lines.append("")

    allowed_gaps = sorted((state.config_snapshot.get("known_gaps") or {}).get("allow") or [])
    observed_gaps = sorted({r.known_gap_id for r in state.results if r.status == Status.KNOWN_GAP.value and r.known_gap_id})
    lines.append("## 已知条件")
    lines.append("")
    lines.append(
        "允许的 known-gap：" + ("、".join(f"`{x}`" for x in allowed_gaps) if allowed_gaps else "无")
    )
    lines.append("")
    lines.append(
        "本次观察到的 known-gap：" + ("、".join(f"`{x}`" for x in observed_gaps) if observed_gaps else "无")
    )
    lines.append("")
    if allowed_gaps:
        lines.append("| 条件 ID | 标题 | 说明 |")
        lines.append("|---|---|---|")
        for gap_id in allowed_gaps:
            info = KNOWN_GAPS.get(gap_id, {"title": "未定义", "description": "该 ID 不在内置条件表中"})
            lines.append(f"| `{gap_id}` | {_table_cell(info.get('title', ''))} | {_table_cell(info.get('description', ''))} |")
        lines.append("")
    pending = [r for r in state.results if r.status == Status.MANUAL_PENDING.value]
    if pending:
        from .workflow import SPEC_BY_ID

        lines.append("## 待人工确认")
        lines.append("")
        lines.append("以下检查点尚未确认，整体状态不会是 PASS。可在操作员完成后使用 `checkpoint` 命令补记，或重新交互执行。")
        lines.append("")
        for result in pending:
            spec = SPEC_BY_ID.get(result.id)
            lines.append(f"### {result.title}（`{result.id}`）")
            if spec and spec.manual_instructions:
                lines.append(spec.manual_instructions)
            lines.append("")

    by_suite: dict[str, list[Any]] = {}
    for result in state.results:
        by_suite.setdefault(result.suite, []).append(result)
    lines.append("## 检查结果")
    lines.append("")
    for suite in _suite_order(list(by_suite)):
        group = by_suite[suite]
        lines.append(f"### {SUITE_TITLES.get(suite, suite)}（{suite}）")
        lines.append("")
        for result in group:
            lines.append(f"#### [{result.status}] {result.title}")
            lines.append("")
            lines.append(f"- 检查：`{result.id}`")
            lines.append(f"- 类型：{'人工' if result.kind == 'manual' else '自动'}；必需：{'是' if result.required else '否'}；会变更：{'是' if result.mutates else '否'}")
            lines.append(f"- 结果：{result.message}")
            if result.known_gap_id:
                lines.append(f"- known-gap ID：`{result.known_gap_id}`")
            if result.manual_note:
                lines.append(f"- 人工备注：{result.manual_note}")
            if result.started_at or result.finished_at:
                lines.append(f"- 时间：{result.started_at} → {result.finished_at}（{result.duration_s:.1f}s）")
            if result.evidence:
                lines.append("- 证据：" + "、".join(_evidence_links(result.evidence)))
            if result.observed is not None:
                lines.append("")
                lines.append("<details>")
                lines.append("<summary>观测数据</summary>")
                lines.append("")
                lines.append(_json_block(result.observed))
                lines.append("")
                lines.append("</details>")
            lines.append("")
    lines.append("## 数据副作用")
    lines.append("")
    if not state.side_effects:
        lines.append("无。")
    else:
        lines.append("数据副作用不回滚；它们由本次操作产生并保留。")
        lines.append("")
        lines.append(_json_block(state.side_effects))
    lines.append("")
    lines.append("## 配置备份与恢复")
    lines.append("")
    if not state.backups:
        lines.append("未备份配置。")
    else:
        lines.append("| 远端路径 | 本地备份 | 存在 | 自动恢复 | 已恢复 | 说明 |")
        lines.append("|---|---|---|---|---|---|")
        for record in state.backups:
            lines.append(
                "| "
                + " | ".join(
                    [
                        f"`{record.get('remote_path', '')}`",
                        str(record.get("local_copy") or ""),
                        "是" if record.get("existed") else "否",
                        "是" if record.get("should_restore") else "否",
                        "是" if record.get("restored") else "否",
                        _table_cell(record.get("restore_error") or ""),
                    ]
                )
                + " |"
            )
    lines.append("")
    if state.clock:
        lines.append("## 夜间时钟")
        lines.append("")
        lines.append(_json_block(state.clock))
        lines.append("")
    lines.append("## 说明")
    lines.append("")
    lines.append("- 本报告由自动工具链生成。`PASS_WITH_KNOWN_GAPS` 明确表示仍有已知条件，不是完全通过。")
    lines.append("- 自动配置回滚覆盖 Pi 时钟与 `pi.restore_files`；GUI 手动设置须按 `WORKFLOW.md` 恢复。")
    lines.append("- 如需从证据复核，使用 `python3 toolchain/acceptance.py --help` 查看命令；所有路径相对本运行目录。")
    lines.append("")
    return "\n".join(lines)

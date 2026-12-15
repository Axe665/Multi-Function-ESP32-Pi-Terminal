"""Data model for the acceptance toolchain.

Kept dependency-free so the toolchain can run on an edge host with only Python
3.11+ and its standard library.
"""
from __future__ import annotations

import json
from dataclasses import dataclass, field
from enum import Enum
from pathlib import Path
from typing import Any


class Status(str, Enum):
    PASS = "PASS"
    FAIL = "FAIL"
    KNOWN_GAP = "KNOWN_GAP"
    MANUAL_PENDING = "MANUAL_PENDING"
    SKIP = "SKIP"
    INFO = "INFO"


class OverallStatus(str, Enum):
    PASS = "PASS"
    PASS_WITH_KNOWN_GAPS = "PASS_WITH_KNOWN_GAPS"
    INCOMPLETE = "INCOMPLETE"
    FAIL = "FAIL"


@dataclass
class CheckSpec:
    id: str
    suite: str
    title: str
    kind: str = "auto"  # "auto" or "manual"
    required: bool = True
    mutates: bool = False
    known_gap_id: str | None = None
    description: str = ""
    manual_instructions: str = ""
    # Preflight checks can be gated on the suites the operator selected.
    when_suites: tuple[str, ...] = ()


@dataclass
class Outcome:
    status: Status
    message: str
    observed: Any = None
    evidence: list[str] = field(default_factory=list)
    manual_note: str | None = None


@dataclass
class CheckResult:
    id: str
    suite: str
    title: str
    kind: str
    status: str
    required: bool
    mutates: bool
    known_gap_id: str | None
    message: str
    observed: Any = None
    evidence: list[str] = field(default_factory=list)
    started_at: str = ""
    finished_at: str = ""
    duration_s: float = 0.0
    manual_note: str | None = None

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "suite": self.suite,
            "title": self.title,
            "kind": self.kind,
            "status": self.status,
            "required": self.required,
            "mutates": self.mutates,
            "known_gap_id": self.known_gap_id,
            "message": self.message,
            "observed": self.observed,
            "evidence": self.evidence,
            "started_at": self.started_at,
            "finished_at": self.finished_at,
            "duration_s": self.duration_s,
            "manual_note": self.manual_note,
        }

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> "CheckResult":
        return cls(
            id=str(data.get("id", "")),
            suite=str(data.get("suite", "")),
            title=str(data.get("title", "")),
            kind=str(data.get("kind", "auto")),
            status=str(data.get("status", Status.FAIL.value)),
            required=bool(data.get("required", True)),
            mutates=bool(data.get("mutates", False)),
            known_gap_id=data.get("known_gap_id"),
            message=str(data.get("message", "")),
            observed=data.get("observed"),
            evidence=list(data.get("evidence") or []),
            started_at=str(data.get("started_at", "")),
            finished_at=str(data.get("finished_at", "")),
            duration_s=float(data.get("duration_s") or 0.0),
            manual_note=data.get("manual_note"),
        )


@dataclass
class RunState:
    run_id: str
    started_at: str
    finished_at: str | None
    apply: bool
    suites: list[str]
    results: list[CheckResult] = field(default_factory=list)
    side_effects: list[dict[str, Any]] = field(default_factory=list)
    backups: list[dict[str, Any]] = field(default_factory=list)
    clock: dict[str, Any] = field(default_factory=dict)
    config_snapshot: dict[str, Any] = field(default_factory=dict)
    config_path: str = ""
    tool_version: str = ""
    overall: str = OverallStatus.INCOMPLETE.value
    aborted_reason: str | None = None
    notes: list[str] = field(default_factory=list)

    def evaluate(self) -> OverallStatus:
        result = overall_status(self.results)
        self.overall = result.value
        return result

    def add_result(self, result: CheckResult) -> None:
        self.results.append(result)

    def add_side_effect(self, kind: str, detail: Any) -> None:
        self.side_effects.append({"kind": kind, "detail": detail})

    def to_dict(self) -> dict[str, Any]:
        return {
            "run_id": self.run_id,
            "started_at": self.started_at,
            "finished_at": self.finished_at,
            "apply": self.apply,
            "suites": self.suites,
            "results": [r.to_dict() for r in self.results],
            "side_effects": self.side_effects,
            "backups": self.backups,
            "clock": self.clock,
            "config_snapshot": self.config_snapshot,
            "config_path": self.config_path,
            "tool_version": self.tool_version,
            "overall": self.overall,
            "aborted_reason": self.aborted_reason,
            "notes": self.notes,
        }

    @classmethod
    def from_dict(cls, data: dict[str, Any]) -> "RunState":
        return cls(
            run_id=str(data.get("run_id", "")),
            started_at=str(data.get("started_at", "")),
            finished_at=data.get("finished_at"),
            apply=bool(data.get("apply", False)),
            suites=list(data.get("suites") or []),
            results=[CheckResult.from_dict(r) for r in (data.get("results") or [])],
            side_effects=list(data.get("side_effects") or []),
            backups=list(data.get("backups") or []),
            clock=dict(data.get("clock") or {}),
            config_snapshot=dict(data.get("config_snapshot") or {}),
            config_path=str(data.get("config_path", "")),
            tool_version=str(data.get("tool_version", "")),
            overall=str(data.get("overall", OverallStatus.INCOMPLETE.value)),
            aborted_reason=data.get("aborted_reason"),
            notes=list(data.get("notes") or []),
        )

    def save(self, path: Path) -> None:
        path = Path(path)
        tmp = path.with_suffix(path.suffix + ".tmp")
        tmp.write_text(json.dumps(self.to_dict(), ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        tmp.replace(path)

    @classmethod
    def load(cls, path: Path) -> "RunState":
        return cls.from_dict(json.loads(Path(path).read_text(encoding="utf-8")))


# Exit codes are documented in README.md and the installed skill.
EXIT_CODES = {
    OverallStatus.PASS: 0,
    OverallStatus.FAIL: 1,
    OverallStatus.PASS_WITH_KNOWN_GAPS: 2,
    OverallStatus.INCOMPLETE: 3,
}


def overall_status(results: list[CheckResult]) -> OverallStatus:
    """Aggregate check results.

    * any failed required check -> FAIL
    * any required check left pending/skipped -> INCOMPLETE
    * any required known gap -> PASS_WITH_KNOWN_GAPS
    * otherwise -> PASS

    Optional checks are reported but do not gate the run. Known gaps are never
    counted as PASS: they cause a distinct overall status and exit code 2.
    """
    required = [r for r in results if r.required]
    if any(r.status == Status.FAIL.value for r in required):
        return OverallStatus.FAIL
    if any(r.status in (Status.MANUAL_PENDING.value, Status.SKIP.value) for r in required):
        return OverallStatus.INCOMPLETE
    if any(r.status == Status.KNOWN_GAP.value for r in required):
        return OverallStatus.PASS_WITH_KNOWN_GAPS
    if not results:
        return OverallStatus.INCOMPLETE
    return OverallStatus.PASS

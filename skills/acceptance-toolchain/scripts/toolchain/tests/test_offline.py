"""Offline tests for the acceptance toolchain.

These tests do not touch the Pi, edge, or cloud. They cover pure model/config/
report logic, TOTP, IPC fragment assembly, and checkpoint bookkeeping.
"""
from __future__ import annotations

import argparse
import base64
import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

TOOLCHAIN_DIR = Path(__file__).resolve().parents[1]
if str(TOOLCHAIN_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLCHAIN_DIR))

from orpi_acceptance import __version__  # noqa: E402
from orpi_acceptance.checks import _new_lines, _window_contains  # noqa: E402
from orpi_acceptance.cli import cmd_checkpoint  # noqa: E402
from orpi_acceptance.clients import totp_code  # noqa: E402
from orpi_acceptance.config import load_config  # noqa: E402
from orpi_acceptance.models import (  # noqa: E402
    CheckResult,
    OverallStatus,
    RunState,
    Status,
    overall_status,
)
from orpi_acceptance.remote_agent import Assembler, record_payload  # noqa: E402
from orpi_acceptance.reporting import render_plan, render_run_markdown, write_run_outputs  # noqa: E402
from orpi_acceptance.runner import select_specs  # noqa: E402
from orpi_acceptance.workflow import CHECKS, KNOWN_GAPS, SUITE_ORDER  # noqa: E402


def make_result(status: Status, *, required: bool = True, known_gap_id: str | None = None) -> CheckResult:
    return CheckResult(
        id="test.check",
        suite="cloud",
        title="测试检查",
        kind="auto",
        status=status.value,
        required=required,
        mutates=False,
        known_gap_id=known_gap_id,
        message="测试消息",
    )


class ModelTests(unittest.TestCase):
    def test_overall_status(self) -> None:
        self.assertEqual(overall_status([make_result(Status.PASS)]), OverallStatus.PASS)
        self.assertEqual(
            overall_status([make_result(Status.PASS), make_result(Status.KNOWN_GAP, known_gap_id="x")]),
            OverallStatus.PASS_WITH_KNOWN_GAPS,
        )
        self.assertEqual(overall_status([make_result(Status.MANUAL_PENDING)]), OverallStatus.INCOMPLETE)
        self.assertEqual(overall_status([make_result(Status.SKIP)]), OverallStatus.INCOMPLETE)
        self.assertEqual(overall_status([make_result(Status.FAIL)]), OverallStatus.FAIL)
        self.assertEqual(overall_status([make_result(Status.FAIL, required=False)]), OverallStatus.PASS)
        self.assertEqual(overall_status([]), OverallStatus.INCOMPLETE)

    def test_window_contains_cross_midnight(self) -> None:
        self.assertTrue(_window_contains(1380, 1380, 420))
        self.assertTrue(_window_contains(0, 1380, 420))
        self.assertTrue(_window_contains(419, 1380, 420))
        self.assertFalse(_window_contains(420, 1380, 420))
        self.assertFalse(_window_contains(720, 1380, 420))

    def test_new_lines_preserves_multiplicity(self) -> None:
        self.assertEqual(_new_lines("a\nb\n", "a\nb\nb\nc\n"), ["b", "c"])


class ConfigAndPlanTests(unittest.TestCase):
    def test_real_configs_load(self) -> None:
        root = TOOLCHAIN_DIR.parent
        cfg = load_config(root / "acceptance.toml")
        self.assertGreaterEqual(len(cfg.allowed_known_gaps), 1)
        self.assertEqual(cfg.get("thresholds.k_min"), 5)
        example = load_config(TOOLCHAIN_DIR / "examples" / "acceptance.example.toml")
        self.assertEqual(len(example.allowed_known_gaps), 0)

    def test_plan_contains_known_gap_and_targets(self) -> None:
        root = TOOLCHAIN_DIR.parent
        cfg = load_config(root / "acceptance.toml")
        text = render_plan(cfg, ["edge", "night"])
        self.assertIn("端→边新批次 k=5", text)
        self.assertIn("夜间", text)
        self.assertIn("允许的已知条件", text)
        self.assertIn("xiaotian_page_auto_sample", text)

    def test_preflight_gating_depends_on_targets(self) -> None:
        edge_ids = {spec.id for spec in select_specs(["edge"], only_preflight=True)}
        end_ids = {spec.id for spec in select_specs(["end"], only_preflight=True)}
        self.assertIn("preflight.edge_settings", edge_ids)
        self.assertIn("preflight.pi_ssh", edge_ids)
        self.assertNotIn("preflight.edge_settings", end_ids)
        self.assertIn("preflight.cloud_health", {s.id for s in select_specs(["cloud"], only_preflight=True)})
        self.assertNotIn("preflight.cloud_health", {s.id for s in select_specs(["local_advice"], only_preflight=True)})

    def test_check_catalog_consistency(self) -> None:
        ids = [c.id for c in CHECKS]
        self.assertEqual(len(ids), len(set(ids)))
        self.assertEqual({c.suite for c in CHECKS}, set(SUITE_ORDER))
        self.assertEqual(sum(1 for c in CHECKS if c.kind == "manual"), 13)
        self.assertTrue(all(c.known_gap_id is None or c.known_gap_id in KNOWN_GAPS for c in CHECKS))


class ProtocolAndCryptoTests(unittest.TestCase):
    def test_totp_rfc6238_vector(self) -> None:
        # RFC 6238 Appendix B, SHA1 secret, 8 digits, T=59.
        secret = "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ"
        self.assertEqual(totp_code(secret, at=59, step=30, digits=8), "94287082")

    def test_fragment_assembler(self) -> None:
        message = {"schema": "orpi.hv.ipc.v1", "id": "x", "ok": True, "result": {"value": "测试"}}
        raw = json.dumps(message, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
        half = len(raw) // 2
        frames = [
            {"schema": "orpi.hv.ipc.v1", "id": "f1", "frag": {"msg": "m1", "seq": 0, "total": 2, "data": base64.b64encode(raw[:half]).decode()}},
            {"schema": "orpi.hv.ipc.v1", "id": "f2", "frag": {"msg": "m1", "seq": 1, "total": 2, "data": base64.b64encode(raw[half:]).decode()}},
        ]
        assembler = Assembler()
        self.assertIsNone(assembler.feed(frames[0]))
        self.assertEqual(assembler.feed(frames[1]), message)

    def test_record_payload_count_and_spacing(self) -> None:
        result = record_payload(
            {"module": 80, "record": "sample.environment", "instance": "x", "values": {"a": 1}, "count": 3, "spacing_ms": 1000},
            "uid",
        )
        samples = result["samples"]
        self.assertEqual(len(samples), 3)
        self.assertEqual(samples[0]["payload"], {"a": 1})
        self.assertLess(samples[0]["recorded_at"], samples[1]["recorded_at"])
        self.assertLess(samples[1]["recorded_at"], samples[2]["recorded_at"])


class ReportingAndCheckpointTests(unittest.TestCase):
    def test_report_outputs_and_checkpoint(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            run_dir = Path(tmp) / "run"
            run_dir.mkdir()
            result = CheckResult(
                id="local.ui_source",
                suite="local_advice",
                title="本地建议来源标签",
                kind="manual",
                status=Status.MANUAL_PENDING.value,
                required=True,
                mutates=False,
                known_gap_id=None,
                message="待人工确认",
                observed={"manual": True},
            )
            state = RunState(
                run_id="test-run",
                started_at="2026-12-15T00:00:00+08:00",
                finished_at="2026-12-15T00:00:01+08:00",
                apply=True,
                suites=["preflight", "local_advice"],
                results=[result],
                config_snapshot={"known_gaps": {"allow": ["local_text_full_on_wait"]}},
                config_path=str(Path(tmp) / "acceptance.toml"),
                tool_version=__version__,
                overall=OverallStatus.INCOMPLETE.value,
            )
            state.save(run_dir / "run.json")
            markdown = render_run_markdown(state)
            self.assertIn("待人工确认", markdown)
            self.assertIn("local.ui_source", markdown)
            write_run_outputs(state, run_dir)
            self.assertTrue((run_dir / "REPORT.md").is_file())
            self.assertTrue((run_dir / "summary.json").is_file())

            shot = Path(tmp) / "shot.png"
            shot.write_bytes(b"fake-png")
            args = argparse.Namespace(
                run=str(run_dir),
                check="local.ui_source",
                status="pass",
                note="人工确认",
                evidence=[str(shot)],
            )
            with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                rc = cmd_checkpoint(args)
            self.assertEqual(rc, 0)
            updated = RunState.load(run_dir / "run.json")
            updated_result = updated.results[0]
            self.assertEqual(updated_result.status, Status.PASS.value)
            self.assertEqual(updated.overall, OverallStatus.PASS.value)
            self.assertIn("evidence/manual/local.ui_source/shot.png", updated_result.evidence)
            self.assertTrue((run_dir / "evidence" / "manual" / "local.ui_source" / "shot.png").is_file())


if __name__ == "__main__":
    unittest.main()

#!/usr/bin/env python3
"""CTest entry point for terminal-owned contracts.

P0: validates schemas, examples and SHA256SUMS, then exercises a few negative
payloads that the schema alone cannot catch (k suppression, L1-out leakage,
cross-field range rules).

Requires jsonschema (development dependency).  When it is missing we exit 77
so CTest reports SKIP instead of a misleading failure; install with:
  python3 -m pip install -r pi_terminal/tools/requirements.txt
"""
from __future__ import annotations

import copy
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main() -> int:
    try:
        import jsonschema  # noqa: F401
    except ImportError:
        print(
            "SKIP: jsonschema not installed; run "
            "python3 -m pip install -r pi_terminal/tools/requirements.txt",
            file=sys.stderr,
        )
        return 77

    sys.path.insert(0, str(ROOT / "tools" / "contracts"))
    import check_contracts as contracts  # noqa: E402

    errors = contracts.check_all()
    if errors:
        for error in errors:
            print(f"[FAIL] {error}", file=sys.stderr)
        return 1

    examples = {
        name: contracts._load_json(path)
        for name, path in {
            "data-schema": ROOT / "contracts/examples/data-schema.blood-pressure.json",
            "telemetry": ROOT / "contracts/examples/telemetry.blood-pressure.json",
            "advice": ROOT / "contracts/examples/advice.blood-pressure.json",
            "model-request": ROOT / "contracts/examples/model-request.trend.json",
            "status": ROOT / "contracts/examples/status.terminal.json",
            "cmd": ROOT / "contracts/examples/cmd.set-cadence.json",
        }.items()
    }

    def expect_error(name: str, payload: dict, needle: str) -> None:
        found = contracts.validate_payload(name, payload)
        if not any(needle in item for item in found):
            raise AssertionError(f"{name}: expected error containing {needle!r}, got {found!r}")

    # 方案 v2.3(1) §5.2：status 是 retained 广播，不能带用户维度。
    status = copy.deepcopy(examples["status"])
    status["userId"] = "u-1"
    expect_error("status", status, "userId")
    status = copy.deepcopy(examples["status"])
    del status["device_id"]
    expect_error("status", status, "device_id")

    # cmd：set_cadence 必须带 interval_s，且只接受白名单命令。
    cmd = copy.deepcopy(examples["cmd"])
    del cmd["interval_s"]
    expect_error("cmd", cmd, "interval_s")
    cmd = copy.deepcopy(examples["cmd"])
    cmd["cmd"] = "rm -rf /"
    expect_error("cmd", cmd, "cmd")

    # k suppression / raw leakage / forbidden L1 keys.
    telemetry = copy.deepcopy(examples["telemetry"])
    telemetry["privacy"]["k"] = 4
    expect_error("telemetry", telemetry, "minimum")

    telemetry = copy.deepcopy(examples["telemetry"])
    telemetry["privacy"]["raw"] = True
    expect_error("telemetry", telemetry, "False was expected")

    telemetry = copy.deepcopy(examples["telemetry"])
    telemetry["aggregates"][0]["k"] = 4
    expect_error("telemetry", telemetry, "minimum")

    telemetry = copy.deepcopy(examples["telemetry"])
    telemetry["userId"] = "u-1"
    expect_error("telemetry", telemetry, "Additional properties")

    telemetry = copy.deepcopy(examples["telemetry"])
    telemetry["aggregates"][0]["min"] = 90
    expect_error("telemetry", telemetry, "Additional properties")

    telemetry = copy.deepcopy(examples["telemetry"])
    telemetry["window"]["to"] = telemetry["window"]["from"]
    expect_error("telemetry", telemetry, "window.to")

    # model request: only L1-out, no raw fields.
    model = copy.deepcopy(examples["model-request"])
    model["data_class"] = "L2"
    expect_error("model-request", model, "L1-out")

    model = copy.deepcopy(examples["model-request"])
    model["metrics"][0]["min"] = 90
    expect_error("model-request", model, "Additional properties")

    model = copy.deepcopy(examples["model-request"])
    model["userId"] = "u-1"
    expect_error("model-request", model, "Additional properties")

    # data schema: kind prefix and min/max.
    data_schema = copy.deepcopy(examples["data-schema"])
    data_schema["records"]["sample.blood_pressure"] = data_schema["records"].pop(
        "measurement.blood_pressure"
    )
    data_schema["records"]["sample.blood_pressure"]["kind"] = "measurement"
    expect_error("data-schema", data_schema, "must match prefix")

    data_schema = copy.deepcopy(examples["data-schema"])
    data_schema["records"]["measurement.blood_pressure"]["fields"]["systolic"]["min"] = 300
    expect_error("data-schema", data_schema, "min > max")

    # advice: confidence range and enum.
    advice = copy.deepcopy(examples["advice"])
    advice["items"][0]["confidence"] = 1.5
    expect_error("advice", advice, "maximum")

    advice = copy.deepcopy(examples["advice"])
    advice["source"] = "cloud"
    expect_error("advice", advice, "is not one of")

    print("[ok] contracts_test: schemas, examples, SHA256SUMS and negative cases")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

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
        }.items()
    }

    def expect_error(name: str, payload: dict, needle: str) -> None:
        found = contracts.validate_payload(name, payload)
        if not any(needle in item for item in found):
            raise AssertionError(f"{name}: expected error containing {needle!r}, got {found!r}")

    # 方案 v2.3(1) §5.2：status / cmd 的 schema 归边仓（contracts/vendor/edge），
    # 端侧只校验「我们发出去的载荷能过边的 schema」。
    Validator = contracts._jsonschema_module()
    edge_dir = ROOT / "contracts" / "vendor" / "edge"
    status_schema = json.loads((edge_dir / "status@v1.json").read_text(encoding="utf-8"))
    status_sample = {
        "schema": "orpi.status.v1",
        "device_id": "orpi-terminal",
        "edge_id": "local-edge",
        "online": True,
        "fw": "0.1.0",
        "version": "0.1.0",
        "link": "wifi",
        "modules": [83, 201],
        "queue_depth": 0,
        "ts_ms": 1762693200000,
    }
    status_errors = list(Validator(status_schema).iter_errors(status_sample))
    assert not status_errors, f"terminal status payload rejected by edge schema: {status_errors}"
    bad_link = dict(status_sample, link="carrier-pigeon")
    assert list(Validator(status_schema).iter_errors(bad_link)), "edge schema must reject unknown link"

    cmd_schema = json.loads((edge_dir / "cmd@v1.json").read_text(encoding="utf-8"))
    for good in ({"cmd": "report_now"}, {"cmd": "ping"}, {"cmd": "set_cadence", "seconds": 300}):
        assert not list(Validator(cmd_schema).iter_errors(good)), good
    # 端侧早期草稿的 interval_s 不在边的 schema 里（additionalProperties:false），
    # 保留为兼容别名可以，但不能当成契约字段对外发布。
    assert list(Validator(cmd_schema).iter_errors({"cmd": "set_cadence", "interval_s": 300}))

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
